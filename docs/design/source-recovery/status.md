# 当前状态

更新时间 2026-11-23。本页只记录当前事实、阻塞项和证据索引。
2026-09-25 至 2026-10-12 的流水记录原样归档于
[history/status-2026-09-25-to-2026-10-12.md](history/status-2026-09-25-to-2026-10-12.md)；
更早的证据见 [progress.md](progress.md)。

## 单方法资源限制（2026-11-21）

- 进程内方案采用单方法 64 MiB 私有工作内存、1 秒告警和 2 秒协作超时。
  资源异常只终止当前方法，其他方法与 records 继续处理。策略和迁移
  边界见 [函数任务设计](../method-tasks.md#单方法资源限制)。
- 现有 `RecoveryScratch` 已改为活跃分配计费，释放时归还额度。
  原生测试验证恰好 64 MiB、超出 1 字节拒绝和释放后重新分配，
  相关三组原生测试通过。11 条 big.abc 定向记录的 7 条完整输出
  和 4 条拒绝证据保持一致，4 份 mjs 通过语法检查。
- `abc_structure` 对方法读取、默认参数、语法和树构建累计单调时钟
  时间。各公共检查点在 1 秒告警一次，超过 2 秒返回带方法 ID 和
  耗时的 `timeout`。嵌套方法独立计时。独立类成员超时时发布显式
  缺口，同一 record 后续成员继续恢复。模块入口或尚缺独立发布证明
  的函数族仍返回 record 级诊断，后续 records 继续处理。
- 类成员内部闭包的读取、准备或树构建超时时，沿原创建位置记录实际
  方法、父方法和创建 PC。含该闭包的成员留缺。同一 record 的独立
  类成员和模块函数仍可发布。复用 `class_deferred/late.abc` 注入可控
  时钟，逐检查点验证 1 秒告警、2.001 秒超时、输出与清单。未修复版
  在闭包超时时提前拒绝整个 record。
- 本次 Release 类成员和超时回归 4/4，固定编译回归 40/40
  （65.388 秒）。big.abc 同批 88 条中 48 份完整源码和位置表逐字节
  一致，26 份 mjs 通过语法检查。另 40 条保留原诊断。证据位于
  `build/review/codex-array-continuation/` 的
  `nested-method-timeout-release-native.log`、
  `fixed-nested-method-timeout-release.log` 和
  `nested-method-timeout-release-88-comparison.json`。
- 新增实编译导出测试以可控时钟核对 999 ms、1 s、2 s 和 2001 ms，
  检查超时成员缺口、其余成员源码、批次续跑分类和跨阶段累计。
  相关原生测试 3/3。Release 固定编译回归 40/40（66.246 秒）。
  big.abc 的 88 条 Release 定向记录中，原 48 份完整源码与位置表
  逐字节一致，26 份 mjs 通过语法检查。比较基线为 9986ae98 的同批产物。
- 同批 Debug 执行 45 条完整。WakeSchemeInterceptor 和 Network 的
  方法触发超时拒绝。CreateToAccountVM 的方法 14314446 在 2082 ms
  超时，同一 record 的其他源码生成并通过语法检查，产物标为
  `INCOMPLETE`。Debug 固定编译回归有三个 for-of 子样例因超过
  2 秒失败。截止时间在公共检查点生效，部分重分析仍有长检查间隔。
- 单方法统一分配入口与任意家族内方法的独立部分输出仍待实现。
  `build/review/codex-array-continuation/` 下的证据为
  `native-method-timeout-final.log`、`fixed-method-timeout-release.log`、
  `method-timeout-release-88-comparison.json`、
  `method-timeout-targeted-88-comparison.json` 与 `fixed-method-timeout.log`。
- EntryAbility 的 `formatNFCSchemeUrl`（3510287）在定向计时中主要消耗在线程
  CPU 上。基线三次的中位数为 1594 ms 墙钟、1593 ms CPU，其中树构建及校验
  为 910 ms，读取路线中的阶段准备为约 360 ms。文件索引在方法计时之外，
  方法字节码读取与模式归一化约 0.1 ms。旧批次的 2110/2608 ms 超时记录
  只有墙钟截止时间，无法分摊旧执行的 CPU 与调度等待。
- `for…of` 合并构建在一个调用内复用已独立验证的迭代身份，正向推导和反向
  校验各自执行。外部证据仍从原始图重建。定向交错重复三次的中位数降至
  697 ms 墙钟、697 ms CPU。CompletionPorts 推导每次从 46 降至 20，
  六次输出的 ArkTS、两种位置表及清单逐字节一致。正式构建通过 24 项定向
  CTest，包括迭代语义、实编译往返、规模检查和单方法超时。证据位于
  `build/review/ordered-worktrees/entry-ability/build/review/` 的
  `entry-timing-comparison.json` 和 `entry-timing-regression-tests.log`。

- `for…of` 试点从实际关闭与端口求解入口采集输入身份、构建及验证次数，
  并在真实导出单条方法报告中拆分墙钟与线程 CPU。EntryAbility 的 3510287
  在当前 Release 基线完整输出，初测 61 次关闭与 20 次端口求解。源码、清单和
  位置表与无打点版本逐字节一致。参见 [性能回归](../performance-regressions.md)。
- 使用方法所有者认证的同一份原始关闭事实后，3510287 的带端口身份只建立及
  独立验证一次，原投影验证继续运行。固定真实导出会拒绝多次同身份验证。
- 完成端口也保留独立验证，复用已认证原始事实。发布后只承认方法所有者持有的
  原始体副本。EntryAbility 3510287 的 Release 五次交错中位数为 727.67→137.69
  ms 墙钟、725.52→137.61 ms 线程 CPU，关闭 61→6、端口 20→2 次。
  四个固定真实输入的全部源码、清单和位置文件逐字节一致。26 项定向 CTest 通过。
  参见 [性能回归与样本](../performance-regressions.md#完成端口的复用与独立验证)。

## 按 record 顺序恢复（2026-11-21）

- 每条 `big.abc` 问题在选定修复前须审视根因、类似场景及统一方案的可扩展性，
  包括语义、所有权和资源问题。追踪哪些恢复路径使用同一份公共分析，比较各路径的
  证明条件。在负责该约束的公共机制中修复，用同根因变体和应有不同行为的相似反例
  验证，记录共性判断、方案的适用前提、已验证和待验证场景。
  反复出现的问题须同时复验新旧代表样例，检查它们是否使用同一份证明，以及公共证明
  是否在阶段交接中丢失或被重复推导。如果多个特性或控制路径会共同触发同一约束，
  分别核对相关条件后再验证代表性组合。
  关闭前须在现有验证记录逐项说明根因是否共用、哪里还会触发、哪些变体可直接复用，
  以及是否由同一机制覆盖。代表样例须验证实际修复的约束或可观察行为，并说明证据
  来自相关阶段或源码端到端验证。公共机制变更后，复验受影响的已通过用例，
  并在现有回归套件保留等价用例与语义反例。暂缺端到端条件时，保留能验证该约束
  的阶段回归并记录集成缺口。清单中的 `complete` 不结束这项审查。
  判定为孤立问题前，核对最接近的等价编译形式或恢复路径，并记录排除共因的证据。
  尚缺的证明或表示及其代表样例继续跟踪。规则见
  [AGENTS.md §1a](../../../AGENTS.md#required-generality-review-for-every-bigabc-decompilation-issue)。
- 按 big.abc 原始 record 实体偏移递增处理。当前引擎重跑最前 20 条。
  旧版首条失败为 AppInit（3501660）。方法 3502445 在标量初始化后建立
  词法环境，原始 PC 8 被误拒。异步前奏证明现在按原序识别私有环境创建
  和其后的本地词法写入，保留原始 PC、promise 寄存器专用性和资源异常边界。
- AppInit 完整产出 ArkTS 和方法位置表。最前 20 条完整数由 14 增至 15，
  原 14 份源码和位置表逐字节一致，11 份 mjs 通过语法检查。固定编译回归
  48/48，原生 async 和超时导出验证 2/2。证据位于
  `build/review/codex-array-continuation/` 的 `record-order-appinit-first20-comparison.json`、
  `record-order-appinit-native.log` 和 `record-order-appinit-compiled.log`。
- 下一条失败为 MigrateTsUtil（3505200）。方法 3506080 外层迭代中有
  两次消费同一内层迭代器的数组解构，后续 close 归类触发 `CloseEntryError::kLoop`。
  实编译重现 `record-order-migrate-repro.js` 位于上述验证目录。旧版默认
  优化重现同一原因链，O0 完整输出。
- MigrateTsUtil 内层获取和缓存 `next` 的步骤现可由累加器、寄存器复制的
  同一值证明，实际方法走过 PC 101–105。旧前奏需要额外的 `LDA`。默认
  优化版曾在 PC 118 进入首个步进时缺少结果合并证明。两个正常步进分别
  在 PC 196 和 PC 274 前闭合，结果寄存器随步进而变。
  同一前 20 条保持 15 份完整，源码、位置表和其余诊断逐字节一致。
  `array_pattern_acquisition_test` 使用已编译输入的内存变体核对消除
  重读后的原边界与来源，并拒绝把其他寄存器当作接收者。原生 3/3，实编译
  回归 50/50。证据见 `migrate-acquisition-big.log`、
  `record-order-migrate-acq-first20-comparison.json` 和
  `migrate-acquisition-final-fixtures.log`。
- 优化布局的 `IteratorStep` 和 `IteratorClose` 现按原始控制流重放。
  步进保留结果写入、耗尽与抛错的区别，关闭验证 `return` 的取值、调用、
  对象检查和原异常优先级。退出活跃性区分正常与异常写入。重复的同一
  指令来源保留一个来源，使迭代耗尽的 `return false` 能触发原有的
  continuation 证明。MigrateTsUtil 越过方法 3506080，当时诊断推进至
  方法 3505486、原始 PC 0 的字面量恢复输入。前 20 条原 15 份完整源码和
  位置表逐字节一致，11 份 mjs 通过语法检查。3506080 耗时 1172 ms
  触发告警后完成。证据见 `record-order-migrate-protocol-first20-comparison.json`。
- default 优化迭代样例完整输出并通过 1152 组 Node 行为对照，覆盖正常
  返回、耗尽、getter 和调用抛错、返回非对象、原错误身份与嵌套关闭顺序。
  数组解构、迭代出口、协议坐标和单方法超时的定向原生验证 7/7。
  证据见 `migrate-final-native.log`。
- MigrateTsUtil 的方法 3505486 现在按原顺序恢复三个条件对象展开。
  构造在后续调用成员读取前完成，选择、属性写入与原始异常由独立验证重建。
  Release 完整输出，无省略方法。default 和 O0 实编译样例各通过 1568
  组 Node 行为对照。证据见
  `build/review/ordered-worktrees/ability-stage/build/migrate-literal/` 的
  `release-record/manifest.json` 和 `release-first20/comparison.json`。
- AbilityStage（3509077）已完整输出并恢复 `super.onCreate()`。共享 SSA
  身份分析证明透明复制仍来自已初始化的私有接收者单元，守护与异常检查由
  原验证负责。独立批次 15→16，原 15 份完整源码和位置表逐字节一致，
  固定编译回归 48/48，相关原生与 CLI 验证 3/3。
- EntryAbility（3509574）已完整导出 ArkTS、入口与方法位置表。方法 3510254
  的并发模块引用按 Ark 运行时使用的请求集合核对，仍拒绝多出或缺失的请求，
  并校验 owning record 与 import slot。实编译 EntryAbility 输出通过，原注解
  `[17,12,17,12,12]` 与重编译注解 `[17,12,12,17,12]` 的集合相同，
  全部 24 个模块请求的位置、来源与 eager/lazy 标记一致。
- 最前 20 条由 15 份完整增至 16 份，原 15 份完整源码和位置表逐字节一致，
  其余 4 条清单项一致，11 份 mjs 通过 Node 语法检查。并发相关 CTest 9/9，
  包括同步与异步实编译回归以及缺失、额外、重复和重排请求的单测。证据位于
  `build/review/ordered-worktrees/entry-ability/build/review/`，包括
  `entry-first20-comparison.json`、`entry-concurrent-tests.log` 与两份
  `entry-annotation-*.json`。未进行实际 Ark TaskPool 执行。
- 首次合并后 Release 重跑前 20 条，完整数由 15 增至 17。AbilityStage 和
  EntryAbility 的源码、入口位置和方法位置与各自独立运行逐字节一致，
  原 15 份完整产物也逐字节一致，12 份 mjs 通过语法检查。MigrateTsUtil
  是该批唯一仍有恢复诊断的 record，另两条跳过。组合验证的编译用例 53/53，
  相关 CTest 18/18。证据见 `record-order-parallel-first20-comparison.json`、
  `ordered-parallel-compiled.log` 和 `ordered-parallel-native-final.log`。
- 紧接的第 21–34 条均完整。第 35 条 ConfigUtils（3527427）的创建者
  3527564 曾因静态初始化器内创建子函数而触发 `ClassSelfOrderError::kObservation`。
  现在以实际初始化器调用为归属，复用整个函数族的私有存储、初始化、异常与
  完成验证。该初始化器自身无 class-self 绑定需求，仍可携带已验证的类作用域。
  同一创建者内其他初始化器仍参与完整验证。
- ConfigUtils 已完整导出源码与两种位置表。第一批 44 条由 39 份完整增至 40 份，
  之前已完整的 39 份及两种位置表逐字节一致，另外 4 条的清单项一致。
  34 份 mjs 通过语法检查。新增静态字段闭包 test 在默认优化和 O0 下均验证了
  单类与同一创建者多类，并比较 Node 调用记录、字段值、描述符与其他类状态。
  既有类相关测试 22/23，`nested_members_800.abc` 在本次与原有构建均返回
  `FamilyEnclosureError::kResourceLimit`。证据见同一目录的
  `config-utils-first44-comparison.json`、`config-utils-static-closure-test.log`、
  `config-utils-classes-tests.log` 与 `config-utils-nested800-*.log`。
- 合并 MigrateTsUtil 与 ConfigUtils 后重新导出前 63 条。该批完整 53 条，
  跳过 9 条，第 59 条 seedrandom（3536575）当时在方法 3536832 报字面量观察诊断。
  原 51 份可用的完整源码和两种位置表逐字节一致，47 份 mjs 通过语法检查。
  前 20 条从原 15 份完整增至 18 份，另两条跳过。定向 CTest 45/45，
  实编译用例 54/54。证据见 `record-order-migrate-config-first63-comparison.json`、
  `ordered-migrate-config-native.log` 和 `ordered-migrate-config-fixtures.log`。
- 此前同一顺序批次中，EntryAbility 的 3510287 达 2110 ms 被标为缺口，
  同一 record 的其他成员以及后续 records 继续输出。后一次前 63 条中该
  record 完整，三种产物与原独立验收逐字节一致。
- 合并迭代身份优化与 seedrandom 修复后，Release 重跑前 63 条。完整 54 条，
  跳过 9 条声明或外部模块记录。此前 53 份完整源码与两种位置表逐字节一致，
  48 份 mjs 通过语法检查。EntryAbility 完整，3510287 在该批结果中未触发
  1 秒告警。最终定向 CTest 23/23，实编译用例 54/54。证据见
  `record-order-final-first63-comparison.json`、`record-order-final-first63.log`、
  `ordered-prefix-final-native.log` 和 `ordered-prefix-final-fixtures.log`。
- 第 64–125 条继续按实体偏移全部完整输出。第 126 条 Lottie `main.mjs`
  （3563843）的 `setQuality` 原先重复占有原 PC 153 起的公共尾部。普通
  switch 的共享前向后继现在由外层控制区域编排，真实 record 完整输出，
  方法恢复了原生 switch。第 100–179 条定向批次 75→76，原有 75 份
  源码和两种位置表逐字节一致，76 份 mjs 语法通过。证据见
  `record-order-100-179-switch-comparison.json`。
- 新增 `shared_follow_cli_test`，覆盖实际五和六条入边、分支值合流、普通
  循环与退出、延迟读取的闭包与箭头、case 顺序、提前退出、`await` 和
  清理。O0/O2 各通过 9340 条 Node 源码对照与 43 条按字节码推导的
  清理对照。`finally` 首份清理处在编译产物的原始保护区，抛出后按原
  派发可执行第二份清理。带贯穿分支的 `for…of` 或 `try/finally`、逐轮
  捕获 `let` 的独立探针仍有显式拒绝。相关 CTest 9/9，详情见
  [原生 switch](native-switch.md#shared-continuation-in-an-enclosing-branch)。
- 第 131 条 HybridRendererBase（3566118）完整输出。方法 3566551 的一个退出
  分支执行另一个自然循环。规划器根据所有外部入口证明该循环的词法归属，
  再以实际退出作用域恢复共同续接。验证器核对所有原边，保留原回边和效果。
  O0 和默认优化实编译复现由 `ControlError::kLoopExits` 转为完整，
  Node 对照覆盖 2,496 组回调顺序、返回值及原抛错身份。附近 7 条完整
  record 的源码和两种位置表逐字节一致，8 份 mjs 通过语法检查。
  原生用例覆盖独立入口、错误父循环以及 200/201 和 400/800 个退出分支。
  第 131 条的入口与部分方法位置表均生成，两个表的已支持位置数组为空。
  证据见 `build/review/ordered-worktrees/entry-ability/build/review/` 中的
  `hybrid-preview-record/comparison.json`、`hybrid-exact-record/manifest.json`
  和 `hybrid-minimal-preview-oracle.log`。
- 第 141 条 PropertyFactory（3572745）完整输出。条件前缀按原短路分支
  恢复，方法 3573283 的属性访问、调用和边复制留在原求值位置。复用上述
  循环退出布局后，方法 3573115 的两个分支内循环也通过验证。独立实编译
  default/O0 各通过 413 条行为对照。
- 四项串行整合后，Release 重跑前 179 条，完整 169 条，跳过 9 条，剩余
  第 149 条 ExpressionManager（3577028、方法 3577861）报 `kLoopExits`。
  原 165 份完整源码和位置表逐字节一致，163 份 mjs 通过语法检查。合并版
  CTest 14/14，实编译回归 54/54。证据见 `record-order-first179-comparison.json`、
  `record-order-first179-native.log` 和 `record-order-first179-fixtures.log`。
- O2 规模探针包含 20/200/201/400 个 case。同一共享尾部的原始直接入边分别
  为 22/202/203/402，各完整恢复原生 switch 并通过 100 组 Node 行为对照。
  证据见 `shared-follow-matrix/fanin/comparison.json`。
- 第 149 条 ExpressionManager（3577028）完整输出。方法 3577861 的正常
  出口经过跳转与边复制后，与三个其他出口到达原 PC 427。规划一次索引私有路径
  的汇合点，只有所有剩余出口指向同一汇合且中间节点没有外部入口、保持完成或
  其他循环归属时，才将私有前缀留在原退出路径。另一个外层汇合及原始边不变。
  原生测试覆盖两种保留路径、途中独立入口或外部边、200/201/400/800 块以及
  跳过复制路径的变体。定向 CTest 8/8。Release 前 239 条由 227 增至 228
  条完整，9 条跳过，2 条仍拒绝。此前完整的 227 条源码与两种位置表逐字节
  一致，222 份 mjs 通过语法检查。证据见
  `record-order-first239-after149-comparison.json`。
- 共享续接矩阵新增 O0/O2 独立运行的多层汇合与边值、带标签内外层转移、
  迭代器关闭与 finally、逐轮闭包和延迟回调。前两类可发布的样例
  （`loopRoutes`、`whenCallback`）共通过 408 组生成源码行为对照。
  Pasteboard 配对 ABC 的 `ProgressBar.initialRender` 通过 12 组 ArkUI
  事件替身对照。带标签转移、关闭与逐轮创建各两组严格复现
  `kLoopExits`、`CloseEntryError::kContinuation` 或
  `EnvironmentRenewalError::kSourceScope`，CTest 明确跳过这六组。
  此外新增挂起后汇合的十个固定 SDK 配置，`await` 的成功、同步抛出、
  异步拒绝和交错激活，以及 O0 生成器的三种恢复方式通过 86 组生成源码
  行为对照。O2 同步生成器和带 finally 的同步、异步生成器在五组配置中
  仍拒绝于 `FunctionEmitError::kKind`。组合验证有 30 项 CTest，
  19 项通过（其中 10 项是新矩阵）、11 项类型化跳过。两套矩阵的 20 份
  ABC 均可重编译到相同字节。统一原始转移归属的接入方式见
  [共享续接](shared-continuations.md)。证据见
  `hidden-shared-continuations/matrix-combined.log`。
- 第 187 条 resourceHandling（3591700）完整输出。方法 3592687 的索引
  初始化留在原 `try` 之前，`forEach` 的属性读取、闭包创建和调用仍在保护区。
  分阶段规划与验证复用字面量成员索引，核对成员原始异常派发与暂存状态。
  成员检查线性遍历，异常快照统一索引，最终语法树仍复核原始作用域。
  O0/O2 实编译复现通过 28 组 Node 对照，移入 `try` 后的 4 组错误捕获均
  被检出。9 条定向记录从 8 到 9 条完整，原 8 条源码、两类位置表、声明和
  元数据逐字节一致，9 份 mjs 通过语法检查。16 项相关 CTest 通过，另外两项
  `phase_reference_test` 和 `joint_selection_source_test` 在 f055d4b5
  基线有相同失败。证据见工作树 `build/review/record-187/` 下的
  `neighbors-final-comparison.json`、`ctest-verified.log` 和两份基线日志。
- 按 record 顺序合并第 149、187 条后重跑前 239 条，源码完整 229 条，
  仅结构输出 9 条（2 条 ABC 注解、7 条原生外部模块引用，均无本地方法），
  仅第 212 条源码恢复仍拒绝。原 227 条完整源码与两类位置表逐字节一致，
  223 份 mjs 通过语法检查。合入已证明的环境声明合并后复测结果相同，
  33 项定向 CTest 为 22 项通过、11 项已知拒绝。两条新源码各有两份位置
  表，位置数组目前为空。证据见
  `record-order-first239-integrated-comparison.json` 和
  `hidden-shared-continuations/matrix-integrated.log`。

- 共享续接矩阵的 `taggedLoops` O0/O2 现在均完整输出。内环可保留词法
  归属一致的当前轮尾部，并让带标签的跳出和本轮普通退出保留不同的到达路径，
  外环更新和公共尾部各有唯一源码归属。两种优化共通过 864 组 Node 差分。
  原图测试覆盖外部入口、错误退出证书以及 200/201、400/800 个拆分节点。
  第 149 和 187 条附近 20 份完整源码、位置表、声明和元数据逐字节一致。
  证据见工作树 `build/review/shared-tagged-loops/` 的两份原图、最终 CTest
  与 `neighbors-final-comparison.json`。机制见 [共享续接](shared-continuations.md#已接入的普通循环续接)。
- 合入带标签转移与环境槽位证书后，七类共享续接场景的 21 个配置为
  12 项通过、9 项类型化拒绝，累计 1,370 组生成源码或 ArkUI 事件对照。
  33 项定向 CTest 总计 24 项通过、9 项类型化跳过，逐轮环境实编译测试通过。
  前 239 条复测仍为 229 条完整、9 条仅结构、第 212 条拒绝。229 条完整
  源码与对应位置表逐字节一致，223 份 mjs 通过语法检查。见
  `hidden-shared-continuations/matrix-tagged-integrated.log` 和
  `record-order-first239-after-tagged-comparison.json`。
- 核对关闭协议在方法准备、异常控制和树校验间的重放入口。
  [性能回归试点](../performance-regressions.md#完成端口的复用与独立验证)
  已接入原始证据所有权、底层计数、阶段计时及真实导出的次数检查。
- 第 212 条的原始环境在 PC 2977 合流，替换环境还到达 PC 3171 的
  catch 侧合流。验证跨轮声明位置时须覆盖这两个方向。守护读取的 JS
  表达式原型使抛错留在原参数位置，保留属性 getter、前置参数和 receiver。
  固定 SDK O0/O2 都生成对应的带名字 TDZ 指令，2,560 个参考轨迹通过。
  证据见 `source-carry-probe`，生产发射保持现有拒绝。
- 合入原始环境恢复前沿证明后，第 212 条的恢复出口为 PC 3158 的成功
  写入到 PC 3160，三个槽位均完成恢复。整个切片前 239 条重新导出，229 条
  完整源码与位置表逐字节一致，223 份 mjs 语法通过，仍有 9 条仅结构和
  第 212 条源码拒绝。25 项定向 CTest 中 16 项通过、9 项类型化跳过。
  可写闭包 O0/O2 补充 2,048 次原指令参考对照，旧轮和新轮共享同一可写
  单元的变体被检出，当前导出明确拒绝。证据见
  `record-order-first239-after-restore-frontiers-comparison.json`、
  `restore-frontiers-main-tests.log` 和 `source-carry-probe/check-writable-carry.log`。
- effectful update 的可写闭包变体使已逃逸闭包在原恢复之后修改旧绑定。
  O0/O2 在 6,144 个原指令参考轨迹中证明新轮可见保存时的值，并检出把
  复制推迟到循环头及跨轮共享同一绑定的错误。新增两份 ABC 重编译字节一致，
  当前两优化级均按类型化拒绝验证。证据见
  `source-carry-probe/check-writable-update.log`。
- 同版本按原顺序定向导出第 240–319 条，79 条源码完整，79 份 mjs 通过
  语法检查。第 251 条 CSGAPageView（3629057）方法 3629468 拒绝于
  `TreeSemanticError::kOperator`。当前整段 1–319 的切片证据为 308 条
  完整、9 条仅结构、第 212 与 251 两条拒绝。新增窗口清单见
  `record-order-240-319-baseline/manifest.json`。
- 第 251 条的只读诊断把拒绝定位到选择保留边。构建已经将保存赋值
  放在经校验的谓词输入，边核验只识别直接的 logical 左臂，遗漏了
  同一个求值节点经谓词子表达式保留的情况。独立候选复用既有
  `selection_truths` 指向的确切输入，并继续核对原存储符号与分支 RHS，
  `abc_semantic --record-source` 定向恢复完整。候选留在
  `record-251-probe`，尚未合入，记录顺序保持第 212 条优先。
- 带名 TDZ 表达式组件以自绑定类的 heritage 触发原名称的词法异常。
  池名解析由显式守护列表请求，同一实体共享不可变拼写。校验核对原始
  守护的名称、来源与两条表达式臂。Node 验证成员查找、前置参数、
  receiver 和原异常身份，生成源码用 O0/O2 重编译后保留 `result` 守护。
  接线须另行证明目标接受 JavaScript 的 class heritage 语法，V10 只提供
  语义前提。ArkTS 输出的此处语法仍待核对。
  证据见 `source-carry-guard`。第 212 条仍等待环境与表达式的组合接入。
- 合入上述循环绑定位置、带名 TDZ 和 `for…of` 优化后的 Release 复测中，
  前 319 条的 308 份完整源码及对应位置表逐字节一致，302 份 mjs 语法通过。
  9 条仅输出结构，拒绝仍为第 212 和 251 条。定向 CTest 为 30 项通过、
  9 项类型化跳过，包含两项真实导出次数检查、规模和图变体、单方法超时导出。
  三套 ISA 定向测试通过，其中迭代器测试执行了 3,997 组 Node 行为对照。
  主线单独导出 3510287，关闭求解 6 次、端口求解 2 次、关闭事实复用 17 次，
  六个输出文件与独立试点一致。证据见 `record-order-first319-integrated-comparison.json`、
  `integrated-ctest.log`、`integrated-perf-ctest.log` 和 `entry-performance-integrated.stderr`。
- 第 212 条和六份 O0/O2 样例在隔离诊断中带着原始 carry 通过方法准备，
  随后首次存储声明被 `CellLifetimes` 拒绝。临时放行会产生看似完整的
  源码。可写更新的行为对照检出错误，第二轮回调抛出 TDZ，本应读到上一轮
  快照。`CellPlan` 现在把原始重置或跨轮槽位映射到确切工作绑定。重置仍由
  原始存储声明，跨轮绑定拒绝同样的延迟声明请求。三个定向 Release CTest
  和原始环境 ISA 样例通过。前 319 条复测仍为 308 条完整，源码和位置表逐
  字节一致，302 份 mjs 通过语法检查，9 条仅结构，第 212 和 251 条仍拒绝。
  证据见 `carry-binding-ctest.log`、`record-order-first319-carry-binding-comparison.json` 和
  `source-carry-probe/projected-phases/incorrect-scope-behavior.log`。
- 并行合入原始快照与恢复操作数（`fee3b2e6`）、私有槽位表达式
  （`fd91065b`）和闭包创建点绑定（`eda16216`）。第 212 条方法 3606359 的
  槽位 1 从 PC 3137 的 `v373` 取快照，PC 3154 使用保存值 `v379`，工作
  图中恢复操作数为 `UseId 1096`。原始控制循环头为 PC 2977。
- 私有槽位表达式在真实打印器的 JS 结果上完成 4,096 次行为比较并检出
  3 个错误变体，保留真 `undefined`、匿名 RHS 名称和裸调用 receiver。
  SDK O0/O2 的类型化解码复核精确带名 TDZ。闭包校验按实际创建点重推导
  原始所有者、槽位与转发符号。实际源码生命周期和这些表达式仍待组合。
- 主线 18 项定向 Release CTest 和原始环境 ISA 样例通过。合入前已能输出
  `branch`，该样例已从历史拒绝断言改为执行行为对照和 TDZ 变异验证。
  同版重新导出前 319 条，308 份完整源码及对应位置表逐字节一致，302 份
  mjs 通过语法检查，9 条仅结构，第 212 与 251 条仍拒绝。见
  `parallel-carry-integration-ctest.log`、`record-order-first319-parallel-carry-comparison.json`。
- 跨轮源码树从实际控制循环取得位置。每个原始初始分配处重置私有待恢复值，
  循环体入口以该值初始化新的 `let`，原始恢复 Store 使用同一个保存操作数。
  构树校验独立核对声明、容器、待恢复值的私有引用及包装属性归属，操作数校验
  复核原始 SSA 关系。显式准备模式使用只读原始图，拒绝从篡改的事实冒用拓扑。
- 在隔离的显式模式复测中，第 212 条方法 3606359 和 late-capture、
  writable-capture、writable-update 的六份 O0/O2 字节码均通过父级载体声明与
  恢复操作数校验。第 212 条使用工作操作 1067 恢复，证据见
  `carried-source-draft/actual-212-properties.log` 和 `fixture-*.log`。诊断在
  原始源码发布门禁处返回拒绝。完整子闭包链和原始词法效果仍须在同一路线上验证。
- 合并 Release 17 项定向 CTest 通过，含子闭包 O0/O2、规模和复用次数检查。
  默认路线对前 319 条仍为 308 条完整、9 条仅结构和两条拒绝。308 份源码及
  对应位置表逐字节一致，302 份 mjs 通过语法检查。证据见
  `carried-source-draft/property-ctest.log`、`record-order-first319-carried-properties-comparison.json`。
- 第 212 条 CSCardSDK（3605539）已输出完整的 JavaScript 模块及双位置表。
  方法 3606359 在 PC 3074 创建真实子方法 3606497。最终验证按原始槽位和 SSA
  核对初始化、快照、恢复和词法读写，保留物理捕获绑定及原始带名 TDZ 守护。
  对使用私有包装的闭包，分阶段输入保留直达调用方的异常端口。首轮同步重入抛
  `ReferenceError`，后续轮次读取上一轮保存的值，包括已初始化的
  `undefined`。打印复用已计入 record 的实际类方法树。
- Release 定向 CTest 25/25。O0/O2 夹具共通过 8,240 次跨轮行为对照并检出
  共享槽位和延后快照变异。循环头捕获样例在源码绑定阶段保留类型化拒绝。
  前 319 条复跑为 309 条完整、9 条仅结构、1 条拒绝。原 308 份源码和双
  位置表逐字节一致，303 份 mjs 通过语法检查。第 251 条 CSGAPageView
  （3629057，方法 3629468）为下一条源码拒绝。整库与 Ark 设备验收待执行。
  证据见 `build/review/codex-array-continuation/carried-source-complete/` 下的
  `first319-final-compare.log`、`ctest-final.log` 和 `node-fixtures.log`。
- 第 251 条 CSGAPageView 已输出完整 JavaScript 模块及双位置表。选择保留边
  复用同一份已校验的谓词输入，继续核对原始保存操作数、存储符号及分支 RHS。
  前 319 条复跑为 310 条完整和 9 条仅结构，原 309 份源码及双位置表逐字节
  一致，304 份 mjs 通过语法检查。Release 定向 CTest 16/16，含副作用顺序、
  分支选择、保存值和控制流变异。800 段合成规模样例在默认 64 MiB 下返回
  资源拒绝，用显式测试额度仍验证 200/201/400/800 扩展和精确字节边界。
  证据见 `build/review/codex-array-continuation/record-251-primary/` 下的
  `first319-compare.log`、`ctest-final.log` 与 `exact-baseline/test.log`。
- 第 320–399 条以输入 SHA-256 相同的 record 索引选取，基线 77 条完整、
  3 条拒绝。按顺序首先处理第 327 条 CNKCubeRender（3675904）。方法
  3676373 的关闭端口已取得证明，阻塞出在更早的普通
  `try/catch`（PC 1181–1266）被误要求为透明转发。保护区和处理器均与
  实际关闭成员不重叠时，保留普通异常控制的所有权。重叠检查复用一次
  原始指令前缀计数，保留关闭、嵌套和异常对应校验。
- 新 O0 夹具覆盖迭代前后的普通 `catch`，共通过 1,200 次 Node 行为对照；
  现有 ISA 夹具和 8 项定向 CTest 均通过。前 399 条的 387 份原源码与
  双位置表逐字节一致，381 份 mjs 语法通过。第 327 条现在拒绝于同一
  record 的派生构造器（3676292）：原始 `supercallthisrange` 在 PC 14，
  随后有真实异常处理器，现有构造器证明拒绝此分阶段输入。
  O0/O2 的独立复现均返回 `DerivedProjectionError::kForwardingHandlers`。
  关闭前后普通 `catch` 的 O2 变体仍在更早的关闭优先级校验拒绝。
  证据见 `build/review/codex-array-continuation/ordered-320-399/`。

## 派生构造器的分阶段接收者证明（2026-11-21）

- 显式范围调用和 spread 共用原始 Before、Commit 和 Catch 的接收者状态。
  只有成功 Commit 初始化接收者。寄存器、同一环境的可证明局部单元及 phi
  共用稀疏值来源求解。隐式 `new.target` 槽也按实际到达值检查。原始守卫
  和实际操作数一一对应，只消除已证实无异常的
  守卫。工作图与方法身份绑定的证明由求值和树校验复用。树校验仍核对语法操作数
  与对应关系。类的真实 heritage 是 ABI 可观察的形参读取，按经校验的操作数计入。
- 六个实编译场景的 O0/O2 都完整恢复，2,304 个 Node 差分场景通过。
  包括零参数、父构造器抛错与重抛、抛错后重试、三路初始化汇合、自定义接收者、
  `new.target` 和成员 getter、参数、调用的执行顺序。帧槽同值复制仍可恢复，
  实际替换会返回类型化拒绝。7 项定向 CTest 通过。前 399 条仍有
  387 条完整、9 条仅结构和 3 条拒绝。原有完整源码与位置表逐字节一致，
  381 份 mjs 通过语法检查。
- 第 327 条通过该证明，首个拒绝推进到方法 3676292 的 PC 535。
  成员 lookup 的快照尚不能与该调用的接收者和独立参数求值组合。现有矩阵还显示
  spread 的帧 callable 复制、闭包接收者读取、成功后二次 `super` 尚未贯通；
  替代对象返回和 `finally` 样例先拒绝于异常区域分析。实际帧转发
  `SuperForward` 仍需原调用帧证明。这些是待验证的覆盖边界。
  见 `ordered-320-399/derived-matrix-final.log` 与该切片的比较结果。

## 分阶段成员引用跨已证明的接收者守卫（2026-11-21）

- 第 327 条原 PC 535 的阻塞来自表达式走廊。已证明无异常的接收者守卫
  仍被计入事件和使用次数。走廊保留原始守卫锚点，求值只计真实语言事件
  与操作数使用，属性 getter、参数执行顺序、调用接收者及异常目标照常校验。
  复用同一表达式走廊，无构造器名、布局或参数数量条件。
- 普通寄存器接收者夹具的 O0/O2 完整恢复。Node 总计 5,376 个对照；
  把参数期间的守卫改为会抛错的守卫后，证明明确拒绝。7 项定向 CTest
  通过。前 399 条原 387 份源码与位置表逐字节一致，381 份 mjs 语法通过。
  词法接收者的两种独立夹具及第 327 条均越过成员调用，推进到子闭包的
  接收者检查，真实方法为 3676153。见
  `ordered-320-399/first399-checked-arguments/` 与对应夹具清单。

## 派生接收者的词法捕获与第 327 条完整导出（2026-11-21）

- 在实际闭包创建点，为绑定计划已解析的父单元加入分析用 SSA 读取。
  复用异常 CFG、成功写入和原始单元作用域，验证所有到达定义均为同一
  调用的接收者。创建须在成功的 `super` 之后，且任何初始化后的父写入
  都不能改变该值。继续使用已证明的子闭包写入约束。捕获证据按创建点和
  单元发布，嵌套普通闭包继续用同一绑定关系转发。
- O0/O2 验证闭包直接读取、跨三条初始化分支汇合、嵌套读取、先捕获后
  初始化的拒绝。父函数创建闭包后写邻接单元的 O2 原件完整，改写同一
  指令的目的单元后拒绝。该特定晚写夹具的 O0 在原始对应检查仍拒绝。
  逐轮环境的隐式续接和分阶段子函数自身的守卫仍需对应证据。
- 定向 CTest 7/7，Node 7,680 个对照和 4 个字节码变体验证通过。
  50/100/200/201/400/800 个捕获需求均完整，单记录导出实测约
  0.028/0.047/0.093/0.093/0.182/0.321 秒。每方法只构建一次稀疏
  SSA，新增查询按直接需求计数，原图验证与写入筛选保持线性扫描。
- 前 399 条为 388 条完整、9 条仅结构、2 条拒绝。新增
  CNKCubeRender（3675904），原 387 份完整源码和位置表逐字节一致，
  382 份 mjs 语法通过。证据见 `ordered-320-399/first399-capture-projection/`。
  下一条为第 328 条 CNKCubeRenderInstance（3676427），方法 3677362
  的 `TreeObligation::kDecisionEdgeCopies`，工作图边 319。

## 迭代完成边的活跃值与第 328 条完整导出（2026-11-21）

- CNKCubeRenderInstance（3676427）的方法 3677362 有四个带
  `break` 的关闭入口。七条可达的原始正常关闭边和耗尽边共享
  PC 1076 的后继。按完成路径消费各自的并行复制，避免任一出口覆盖
  其他出口的活跃值。关闭错误直接保留原异常派发。边 394、538、676
  由完整关闭结果关系证明不可达。
- 源码树使用现有的标签块，将每条可证的非空复制计划放到对应
  `break` 关闭成功后的续接。树流校验重新关联原始入口、退出边和
  复制操作数。词法生命周期检验控制拓扑，活跃值放置检验另有求值
  与 phi 输入。等价复制按边规范化一次。透明 try 退出走廊按后缀缓存。
- 定向 CTest 15/15。常驻测试的五个生成模块共通过 1,170 次
  行为对照，其中多路退出夹具也包含捕获参数的箭头闭包。另四个
  O0 夹具对实际生成模块运行 18,000 次对照，
  覆盖空迭代、多路 `break`、嵌套跳出、`continue`、关闭返回
  非对象与 getter/调用异常。将第一个 break 错接到第二条复制路径后，
  独立行为对照检出了返回值和尾部调用参数的变化。
- 2、4、8、16、32、50、100 条提前退出的独立 O0 记录均完整。
  200 和 201 条提前退出的试件触发既有方法超时。仍有 O2 和部分
  用户 catch 变体在较早的关闭入口或保护证明处拒绝。若一条退出
  穿过多次关闭且之间仍有活跃复制，后续需证明其逐阶段放置。
- 前 399 条复扫为 389 条完整、9 条仅结构、1 条拒绝。原有
  388 份完整源码和位置表逐字节一致，383 份 mjs 通过语法检查。
  下一条是第 376 条 CKAnimation（3706364），方法 3707559 在
  树流结构校验处拒绝。证据见 `ordered-320-399/first399-closed-copy-proof/`、
  `first399-closed-copy-proof-comparison.json`、`328-closed-copy-proof-ctest.log`
  与 `exhaustion-fixtures/closed-proof-oracle.log`。

## switch 的直接退出与第 376 条完整导出（2026-11-21）

- CKAnimation（3706364）的方法 `updateStatusBasedOnInternalTime`
  （3707559）有两条 case 匹配边直接到达 switch 后共同的返回块。
  旧投影把该块同时放在 case 与 switch 后，造成同一 ExprId 两次归属。
  现在按每条匹配边发射已验证的复制和 switch 退出，外围控制只发射一次
  公共块。正文贯穿与未匹配边继续使用各自的原始边。树流和词法作用域
  核对同一退出端口。
- 定向 CTest 10/10。O0/O2 共有 18 份独立导出通过 14,256 次行为对照。
  覆盖多个 case 直接跳到尾部、值传输、外层分支、循环、闭包以及抛错。
  删除直接退出的 break 会误入下一 case，行为对照可检出。50、100、
  200、201 个直接退出的 O2 夹具完整。try 包裹的同类夹具继续在异常
  控制投影阶段给出有定位的归属拒绝。
- 前 399 条复扫为 390 条完整、9 条仅结构、0 条拒绝。原 389 份
  完整源码和位置表逐字节一致，384 份 mjs 通过语法检查。
  第 400–479 条定向复扫为 79 条完整、1 条拒绝。第 408 条
  AnimationUtils（3726265）的方法 3727804 在 PC 238 拒绝求值
  活跃覆盖，保留消费位置 PC 413。证据见
  `ordered-320-399/first399-verified-switch-exits-comparison.json`、
  `376-verified-switch-exits-ctest.log`、`376-fixtures/oracle-final.log`
  与 `ordered-400-479/baseline/manifest.json`。

## 第 408 条的嵌套字面量操作数（2026-11-21）

- AnimationUtils（3726265）的 `createKeyframeStates`（3727804）使用
  PC 238 产生的整数作为 PC 413 的嵌套属性读取下标。通用跨块融合错误
  地把外部值移入已归属的对象字面量，造成内联源操作无归属。数组和对象
  现共用既有嵌套归属索引。外部值保留在已验证的原始定义处。
- 加入跨异常域的早期计算键及伪造内联的单测。五种源码的 O0/O2 共十份
  导出通过 1,440 个 Node 对照，五份由拒绝变为完整。定向 CTest
  12/15，三个失败在基线以同样的断言复现（`literal_plan_test`、
  `phase_reference_test`、`literal_field_forests_source_test`）。
- 前 399 条的 390 份完整源码及第 400–479 条的 79 份完整源码与
  对应位置表逐字节一致。第 408 条
  越过求值活跃覆盖，推进到循环携带环境的源码作用域。PC 261 的词法初始化
  位于首次循环头前，正文及更新读取在循环内。现有放置证据要求所有读写
  都在循环体内。原始路径探针在 PC 263 循环头前识别出两种不同的
  代际：首次环境在 PC 261 初始化；恢复后新环境在 PC 448、462
  读取并于 PC 470 写入。恢复需要让这些操作访问尚未交给循环体的
  新一代，保留旧闭包的原绑定。证据见
  `ordered-400-479/literal-operand-boundary-comparison.json`、
  `literal-boundary-prefix399-comparison.json`、`408-fixtures/oracle.log`、
  `408-literal-final-ctest.log` 和 `408-frontier-probe/trace.log`。

## 第 408 条的循环携带环境（2026-11-21）

- `AnimationUtils` 的首次初始化和每轮更新都访问进入循环头前的新一代。
  原始相位图从首次分配与拷贝完成的边正向分类，并从循环头和实际访问
  逆向核对所有入口。闭包使用每轮独立的绑定。普通的循环头前读写使用
  私有待交接绑定，复用相同的盒装读写，保留拷贝时点。省略读取仍要求
  现有求值分析证明绑定已初始化且读取结果没有可观察的消费者。
- 定向 CTest 12/12，词法环境实编译 14 份通过 Node 对照。等价变体覆盖
  O0/O2、首次初始化、`continue`、外层 `catch` 和更新回调改写旧闭包。
  伪造的访问证据会被拒绝，既能从已安装代际进入又能从待交接代际进入的
  handler 不能取得固定绑定。另有含 `break` 的 O2 组合仍在上游异常
  控制结构拒绝，发生在本证明之前。
- 前 479 条为 470 份完整源码、9 条仅结构、0 条拒绝。已有 469 份
  源码与位置表逐字节一致，464 份 mjs 通过语法检查。第 480–559 条
  为 75 份完整源码、5 条拒绝。按顺序下一条为第 485 条 `CKPickerView`
  （3770861，方法 3772197），拒绝为 `ExceptionControlError::kStructure`。
  证据见 `ordered-400-479/pending-prefix479-comparison.log`、
  `ordered-400-479/408-pending-native-tests.log` 和
  `ordered-480-559/baseline/manifest.json`。

## 第 485 条的共享异常区域出口（2026-11-21）

- `CKPickerView`（3770861）的 `3772197` 方法在 PC 464 和 483 离开同一个
  受保护分支，原始后继都是 PC 623。两个空出口单元被误判成循环的多个
  后继。公共异常控制投影现在按异常区域、保护体或 handler、实际目标
  相位识别同一普通循环后继。原始入边与各自的值传输一并保留。
- 定向 CTest 22/22。原生投影测试覆盖 2、3、200、201、400、800 条
  入边和同目标的独立 handler。新增 O0/O2 夹具通过 1,152 个 Node
  对照，覆盖多条 `break`、不同值传输、跨两层循环的 `break` 和
  `continue`、回调抛错。另一个 O2 handler 夹具仍在循环出口拒绝，
  有一条路径先经过尚未归入循环的值传输区段。
- 前 559 条定向复扫为 546 份完整源码、9 条仅结构、4 条拒绝。
  原有 545 份源码和位置表逐字节一致，540 份 mjs 通过语法检查。
  按顺序下一条是第 516 条 `CubeImageHandler`（3815082），方法 3815667
  在 PC 461 报 `LiteralError::kObserved`，保留 `kLiteralNesting` 见证。
  证据见 `ordered-480-559/final-prefix559-comparison.log`、
  `485-final-tests.log` 和 `485-final-compiled-tests.log`。

## 第 516 条的共享字面量操作数（2026-11-21）

- `CubeImageHandler`（3815082）的方法 3815667 在 PC 452 加载立即数，
  PC 461 和 494 的两个除法共用它。字面量原先要求两处求值树各自独占该
  操作。构建器现在识别共享的无副作用立即数拷贝，独立校验每次源码
  使用的精确原始值，保留加载位置的 anchor。getter、强制转换、抛错
  和有引用身份的值继续由原求值与存储证明约束。
- O0/O2 夹具通过 1,680 个 Node 对照，覆盖平面对象、嵌套对象、数组、
  对象构造后的调用继续使用同一值、getter 顺序、数值转换和异常。
  共享 getter 结果的反例维持原诊断。200、201、400、800 个字段的
  定向输出通过字段值、读取次数及提前抛错检查。相关实编译套件 5/5，
  定向 CTest 14/15，`literal_plan_test` 第 1139 行与先前基线同样失败。
- 前 559 条定向复扫为 547 份完整源码、9 条仅结构、3 条拒绝。原有
  546 份源码和位置表逐字节一致，541 份 mjs 通过语法检查。按顺序
  下一条为第 536 条 `CKTransformOperations`（3830865，方法 3831366）。
  证据见 `ordered-480-559/516-census-prefix559-comparison.log`、
  `516-census-native.log` 和 `516-census-compiled.log`。

## 第 536 条的类名绑定需求（2026-11-21）

- `CKTransformOperations`（3830865）的方法 3831366 进入封装类的成员树
  时没有词法单元求值计划。捕获校验原先对使用类名作用域证明的成员
  统一要求此计划。现在由现有的成员级证书核对类名绑定需求和源码
  对应是否一致。无需类名的成员可继续，确需类名的成员仍须证明原始
  捕获地址和只读访问，普通捕获验证继续运行。
- 原生用例对同一份封存证明核对缺少计划时的双向结果。O0/O2 实编译
  对照覆盖类名自引用、模块变量访问和闭包中的活绑定更新。类相关定向
  CTest 21/21 通过。另一个规模套件的 800 层嵌套成员在修复前后均以
  `FamilyEnclosureError` 值 3 退出。
- 前 559 条定向复扫为 548 份完整源码、9 条仅结构、2 条拒绝。原 547
  份完整源码和位置表逐字节一致，542 份 mjs 通过语法检查。下一条拒绝
  为第 551 条 `CKWidgetTracer`（3838374，方法 3838865，PC 18）。
  证据见 `ordered-480-559/536-prefix559-comparison.log`、
  `536-proof-tests.log`、`536-probe/scope-members-differential.json` 和
  `536-probe/` 的 `*.scale800.log`。

## 第 551 条的类成员读取上下文（2026-11-21）

- `CKWidgetTracer`（3838374）的原回执保留静态初始化器 3838865 在 PC 18
  的封闭读取拒绝。条件路径已能读取初始化器，实际在方法 3838620 的
  `for…of` 异常控制分析中受阻。收集类自引用证明时，初始化器已收到
  record 模块上下文，类成员读取却遗漏了同一输入，未能进入已有的
  迭代器关闭与完成路径验证。
- 类构造器、成员和后代共用读取入口，现在传递同一 record 的模块上下文
  与所有者，核对文件与方法所属 record。源码发布仍使用独立的模块封装
  证明。O0/O2 实编译样例从拒绝变为完整，并用 Node 验证正常迭代、
  关闭会抛错时保留回调异常及关闭执行一次。外层 TDZ 反例保留原诊断。
  类相关定向 CTest 21/21，800 层嵌套成员仍复现基线的
  `FamilyEnclosureError` 值 3。
- 前 559 条定向复扫为 548 份完整源码、9 条仅结构、2 条拒绝。548 份
  已有完整源码及位置表逐字节一致，542 份 mjs 通过语法检查。第 551 条
  的首个阻塞推进到方法 3838811、PC 144 的成员调用求值。
- 下一阻塞已在 O0/O2 下缩减到 `ctx.map.set(key, new Ctor(label, ctx.index++))`。
  后缀自增嵌套在普通调用或二元表达式，以及直接作为参数但前一参数有
  调用副作用时，均复现同一引用拒绝。直接传递自增值和只读构造参数均
  能恢复，字面量包裹更早在字面量求值验证拒绝。现有成员更新计划仅索引
  直接参数，并要求更新紧邻外层调用。扩展应证明实际参数的求值树、属性
  读取和调用接收者，并保留 Get/ToNumeric/Set、调用和异常的相对顺序。
- 证据见 `ordered-480-559/551-prefix559-comparison.log` 及 `551-probe/`
  的 `test-red.log`、`test-green.log`、`tests.log`、`trace.log` 和
  `postfix-argument-matrix.json`。

## 第 551 条的嵌套成员更新参数（2026-11-21）

- 普通控制流的成员更新从原始 def-use 中分离更新内部使用与自增结果的
  唯一外部使用，再用共用参数树索引定位实际调用。参数树中的有序输入
  使用现有可见用法证明，已证实的词法守卫不构成第二次源码读取。
- 更新内部仍证明原 Get/ToNumeric/运算/Set 的必经顺序。只折叠更新
  自己的已核对操作数，外层参数中的其他有序操作保持可见。独立的普通
  求值校验在外层参数树消费原 Set 位置，调用证明另行校验属性引用与
  接收者。每个索引按 operation/use 一次构建。
- O0/O2 新增 96 个 Node 对照，覆盖构造器、普通调用、算术、前置参数
  副作用、闭包捕获构造器与多个自增参数，比较接收者、旧值和各步骤的
  异常顺序。原生成员更新套件共 6366 个差分、8 个变异，相关定向
  CTest 12/12。O2 下 200/201/400/800 个独立调用都完整输出并通过
  取值顺序和接收者检查，导出墙钟为 34/34/62/120 ms。
- 真实第 551 条越过方法 3838811、PC 144 的成员调用拒绝。回执进入
  类名打印规划，报告方法 3838565 的 `kUnsupportedContext`。诊断构建
  定位到准备方法 3838620 的变量投影时，`BuildRecoveryFlow` 返回
  `kOwnership`。真实记录仍待恢复。前 559 条复扫中 548 份完整源码
  及位置表逐字节一致，9 条仅结构，2 条拒绝，542 份 mjs 通过语法检查。
- 证据见 `ordered-480-559/551-member-update-final559-comparison.log`
  及 `551-member-update/` 的 `verified-tests.log`、
  `final-member-evidence.log`、`scale/results.json` 和 `projection-probed.log`。

## 第 551 条的原始求值位置保留（2026-11-21）

- `CKWidgetTracer`（3838374）的方法 3838620 在 `for…of` 的转发路径
  使用类名捕获。变量恢复证明该读取已经初始化，别名清理随后省略了保存
  它的语句。重建恢复流时，异常转发仍需要该读取的源码出现位置，以核对
  原始守卫及处理器对应关系。
- 恢复流从已有的原始异常求值证据构建一次索引。丢弃区域分析和投影清理
  共用该索引，因此即使读取本身已证实不会抛错，也能保留对应的求值位置。
  这条规则适用于所有显式原始求值需求，需求存在时才建索引，索引与临时
  空间计入现有内存限制。初始化与异常分类沿用原验证。
- O0/O2 对照覆盖循环前及循环体内的捕获读取，比较正常求值顺序、关闭
  执行一次以及关闭抛错时保留原始回调异常。需求索引单测覆盖普通、守卫、
  数值转换、迭代器、异常转发及仅资源需求，并验证 1/200/201/400/800
  个事件的精确预算与投影。条件选择后捕获的探针在更早阶段仍有独立拒绝。
- 前 559 条定向复扫为 549 份完整源码、9 条仅结构、1 条拒绝。之前的
  548 份完整源码及位置表逐字节一致，543 份 mjs 通过语法检查。第 552 条
  `CKWorkletGestureController` 仍在方法 3839709、PC 1082 的条件前缀拒绝。
- 扩展 CTest 中 12 项通过。三项转发单测在同一个变异断言处失败，撤下
  本修复并重建后复现了相同失败（`for_of_iteration_test.cc:201`）。证据
  见 `ordered-480-559/551-original-demand-final559-comparison.log` 及
  `551-member-update/forward-alias/` 的 `rebuilt-tests.log`、
  `baseline-forwarding-tests.log` 和 `variant-results.json`。

## 第 552 条的带异常条件前缀（2026-11-21）

- `onGestureRecognizerJudgeBegin` 的 PC 1082 位于短路条件候选的前缀内。
  该分支的一侧包含独立语句，控制计划已给出前缀入口、汇合后的延续和
  最终谓词。树构建对分阶段程序关闭语句表示选择，将该区域送进线性表达式
  路径，触发 `DecisionPrefixError::kPrefixArms`。
- 在 `try` 中把有副作用的独立 `&&` 或 `?:` 放进短路条件前缀，O0/O2
  四项都复现同一拒绝。去掉 `try` 的四项，以及保留 `try` 但只用线性
  前缀的两项都完整。共性是前缀中已有独立分支和语句求值位置，是否能使用
  语句表示由原控制区域、每条边的复制和异常派发共同校验。
  探针见 `ordered-480-559/552-probe/` 的 `prefix-probe.log` 与
  `prefix-variant-matrix.json`。
- 单入口条件区域需要独立语句时，异常与普通路径共用原有条件语句表示。
  语句仍在原惰性分支执行，普通工作栈在结束谓词前停下。独立校验共用
  普通语句操作及出边的验证，Before 恢复异常暂存，Commit 对应谓词与 phi
  复制。由选择表达式完整拥有的分支继续使用原表示。分阶段路由仅对区域
  前缀判断语句需求，按实际决策链接数预留语句空间。
- O0/O2 共 8704 个比较，覆盖单臂、双臂、连续谓词、表达式选择与语句
  分支混合、`for…of` 关闭、闭包、`await`、`finally`、接收者与 catch
  读到的原值和异常身份。其中 64 个 `cleanup` 自己抛错的用例按原 ABC
  校验，正常清理调用受同一处理器保护，会再进入异常清理一次。语句规模
  O2 的 200/201 条完整，400 条止于记录规划，800 条报告方法内存限制。
- 第 552 条 `CKWorkletGestureController` 已完整输出。前 559 条复扫为
  550 份完整源码、9 条仅结构，原 549 份完整源码及位置表逐字节一致，544
  份 mjs 通过语法检查。18 项定向 CTest 中 17 项通过，`decision_prefix_test`
  的 `BuildEvaluationPlan` 断言在撤下修复并重建后同样失败。证据见
  `ordered-480-559/552-statement-final559-comparison.log` 以及
  `552-probe/` 的 `commit-tests.log`、`baseline-decision-test.log`、
  `expanded-prefix-results.json` 和 `expanded-finally-O{0,2}-instructions.jsonl`。
- 按顺序导出第 560–639 条，其中 43 条完整、34 条模块上下文失败、3 条
  路由拒绝。第 563 条 `detector/shared` 是最早的拒绝，方法 3845425 在
  PC 110 的 `getiterator` 未获表达式形态。该处进入求值规划，早于树构建。

## 第 563 条的循环体局部异常处理（2026-11-21）

- O0/O2 的普通循环、可抛错的 `catch` 和显式重抛均完整。空 `catch`、
  `catch` 中继续迭代、包含空 `catch` 的捕获闭包六项均复现 `getiterator`
  拒绝。协议扫描识别到获取和候选关闭区域，关闭入口推导构建分支别名索引
  时遍历不可达的关闭分支。真实方法的 PC 165 与 O0/O2 探针的 PC 91/66
  均没有支配遍历编号，也没有 SSA 读取，故在求值规划前返回
  `CloseEntryError::kPayload`。
- 证据见 `ordered-560-639/563-probe/` 的 `loop-variants.json`、
  `swallow-O{0,2}-boundary.log`、`catch_throws-O{0,2}-evaluation.log`
  和 `close-probed-{real,O0,O2}.log`。
- 迭代的 advance、done、value、耗尽边和循环头由共同的相位索引证明并按
  protocol 发布。关闭证明复用这些边界，求值身份直接消费已独立校验的结果，
  省去一次关闭入口推导。不可达原始相位没有 SSA 读取。对没有关闭入口的
  循环，从 value 的成功 Commit 沿原始正常与异常边验证，所有路径必须留在
  本次迭代或回到原循环头。提前返回、向外传播异常和跨出循环均需已有关闭
  证明。普通 `catch` 仍保留自己的派发和作用域。
- O0/O2 共 4320 个运行对照，覆盖空捕获、继续迭代、捕获闭包、前后两个循环
  分别无关闭和有关闭、显式重抛、迭代各步骤抛错和关闭异常优先级。27 项定向
  CTest 中 25 项通过，两项 `for_of_user_try_member` 测试在撤下修复后同样
  失败于 `for_of_iteration_test.cc:201`。O2 在同一保护体执行 200/201/400/800
  次调用的样例全部完整导出，三次墙钟中位数为 29/30/52/98 ms。
- 扩展样例的 O0/O2 嵌套内层不关闭、`finally` 和处理程序提前返回均导出。
  嵌套外层无关闭但内层可关闭的样例推进到独立树恢复校验，循环体含 `await`
  的 O2 样例仍在表达式构建停止。当前无关闭退出以原始自然循环及其继续入口为边界。
- 第 563 条 `detector/shared` 已完整导出。前 639 条定向复扫为 594 条完整、
  9 条仅结构、34 条模块上下文失败和 2 条路由拒绝。原有 593 份源码及位置表
  逐字节一致，588 份 mjs 通过语法检查。证据见
  `ordered-560-639/563-final639-comparison.log` 及 `563-probe/` 的
  `oracle.log`、`commit-tests.log`、`verification-tests.log`、
  `baseline-tests.log` 和 `expanded.log`。
- 下一条路由拒绝为第 582 条 `tokenize`，方法 `emitToken`（3853477）首个
  捕获请求为深度 0、槽 1，在创建点未满足 `kLanguage` 域要求。该槽的读取后
  存在 PC 10、360、382 的 Hole 守卫，且 PC 366、388 会写回同一槽。需核对
  该捕获的所有读写，以及创建和实际调用时的初始化事实。见
  `ordered-560-639/582-probe/record-source.jsonl` 和 `method-insns.jsonl`。

## 第 582 条的默认参数捕获守卫（2026-11-21）

- `emitToken` 的槽 1 在默认参数 PC 6 读取，PC 10 保留原 Hole 守卫。模块创建
  点 PC 55 可以捕获尚未初始化的槽。共享捕获汇总曾为旧签名证明额外加入
  `kLanguage`，把条件性参数读取提升为创建时初始化要求。
- 两条签名路径按已验证的原始守卫发布相同的 `kGuarded` 要求。无守卫的旧
  读取仍需 `kLanguage`；同槽的其它访问按既有规则合并。捕获诊断保留实际
  读取 PC，延迟声明仍需创建作用域和第一笔初始化写入证明。无额外图遍历。
- 模块与工厂作用域、一个或多个默认参数、只读及后续写入的 16 个 O0/O2
  拒绝全部恢复。独立运行对照比较 464 个轨迹事件，覆盖初始化前调用、显式
  传参绕过默认值、初始化异常、RHS 强制转换及动态作用域实例。转发闭包、对象
  方法、类方法、async 和同槽多个默认值的 O0/O2 另比较 50 个事件。生成器探针
  仍在 `FunctionEmitError` 值 1 拒绝。
- 35 项定向 CTest 通过。原 800 层类成员嵌套压力样例仍在基线上复现
  `FamilyEnclosureError` 值 3。合成用例验证有守卫可延迟初始化，无守卫仍拒绝。
- 第 582 条 `tokenize` 已完整导出。前 639 条为 595 份完整源码、9 条仅结构、
  34 条模块上下文失败及 1 条路由拒绝。原 594 份完整源码及位置表逐字节一致，
  589 份 mjs 通过语法检查。证据见 `ordered-560-639/582-captured-default639-comparison.log`
  和 `582-probe/` 的 `observer-baseline.log`、`capture-probed.log`、`oracle.log`、
  `contexts-oracle.log`、`commit-tests.log`、`class-scale-baseline/result.log`。

## 第 586 条的原生枚举耗尽与外层续接（2026-11-21）

- `pako.esm` 的 `assign`（3855136）内层 `for…in` 耗尽边直接回到
  外层循环头。原树已用自然续接表达此边，来源校验只认识属于内层循环的
  合成 `break`。实编译的 O2 嵌套循环、条件体、外层抛错、嵌套枚举、
  显式 `break` 以及外层具名 `continue` 六个原拒绝均恢复。
- 两种原生枚举从同一树流校验发布来源归属。按已证明的原始耗尽边找到
  不会遍历的分支，只认领原边相同的合成跳转。普通显式跳转继续核对目标、
  源位置及对应树语句。每个耗尽点常数工作，无新增边扫描或边索引。
- 新增 O0/O2 源码回归比较 200 个 Node 执行轨迹，含零次枚举、空组、
  跳过或中止、外层尾部、采集/回调异常和原生迭代器关闭。该用例在基线
  的 O2 来源校验失败。相关 31 项 CTest 中 19 项通过，另 12 项在基线与
  候选均触发 `for_of_iteration_test.cc:201` 的已有转发变异断言。
- 前 639 条仍为 595 份完整源码，源码和两类位置表逐字节一致，
  589 份 mjs 通过语法检查。唯一改变的记录是第 586 条，后续首次拒绝为
  `inflate_fast`（3856844）的 `ControlError::kLoopExits`。
  证据位于 `ordered-560-639/586-exhaustion639-comparison.log` 和
  `586-probe/` 的 `flow-big-record.log`、`for-in-more-candidate.log`、
  `fixture-red.log`、`commit-tests.log`、`baseline-native.log`。

## 第 586 条的退出路径循环嵌套（2026-11-21）

- `inflate_fast`（3856844）有九个自然循环。只在退出路径上执行的数个
  循环原为同级，旧的一轮入口归属更新跨不过后续分岔。原始支配区间
  现在可以一次提出这些循环的共同词法父级，之后复用退出路径计数和
  独立控制验证。候选分配没有改动原始边。支配推导只遍历一次循环头。
- 八个独立 O0/O2 基线拒绝全部恢复。新增实编译回归比较 252 次 Node
  执行轨迹，覆盖提前 `break`、外层 `continue`、`return`、条件回调、
  公共尾部和异常顺序。原生验证涵盖外部入口反例及 200/201、400/800
  分岔链，800 层工作量低于 400 层的三倍。19 项定向 CTest 通过，已有
  ISA 循环对照也用候选二进制通过。包含原生 catch 的独立变体仍保留原
  `ExceptionControlError` 值 6。
- 前 639 条仍为 595 份完整源码，595 份源码和各自的两张位置表逐字节
  一致，589 份 mjs 通过语法检查。第 586 条是唯一诊断变化，首次拒绝从
  `inflate_fast` 推进到 `inflate$2`（3855780）。
- `inflate$2` 的多条内层退出汇入工作图节点 430。它只能到共同尾部的
  返回，另有部分提前返回路径绕过它。常规退出扩展将这段共享尾部吸入
  外层循环后，多个内层循环留下两个正常目的地。诊断专用的尾部保留
  实验通过循环出口阶段，推进到节点 378 的重复所有权。后续需要同时
  证明共享尾部边界及到达各续接的原始边。
  证据见 `ordered-560-639/586-inflate/` 的 `loop-control.log`、
  `reps-candidate.log`、`fixture-red.log`、`oracle.log`、
  `tests-candidate.log`、`forest-test.log`、`compiled-corridors.log`、
  `prefix-comparison.log`、`shared-tail/receipt.jsonl`。

## 第 586 条的跨循环共享尾部（2026-11-22）

- `inflate$2`（3855780）在已确认的外围循环退出边中，有多个词法
  作用域汇入同一个目的地。原始出边为该共享续接提供候选位置。
  提前返回路径仍可留在退出循环内的分支中，原始边和复制由既有校验
  验证。前向区域与普通结构化树共用退出布局推导，前向校验重新核对
  原始边及作用域。刚才人工保留尾部暴露的重复所有权随之解除。
- 新原生测试覆盖任意数量子循环汇合，以及旁路提前返回。原基线与
  分别禁用两项修正的构建均拒绝。验证覆盖篡改退出目的地、200/201、
  400/800 规模和 800 层工作量低于 400 层的三倍。19 项定向 CTest
  通过。独立真实编译的 switch 贯穿 O0 变体依旧拒绝，属于尚待核对
  的出口归属问题。
- 前 639 条仍为 595 份完整源码，源码及各自两类位置表逐字节一致。
  589 份 mjs 通过语法检查。第 586 条是唯一诊断变化，99 个方法构建
  成树后，模块目标作用域校验在已有树存储再次计入余量时触发
  `FamilyEnclosureError::kResourceLimit`。证据见
  `ordered-560-639/586-inflate2/` 的 `tests-candidate.log`、
  `prefix-comparison.log`、`repro-prototype.log` 和 `enclosure.log`。

## 第 586 条的模块目标校验借用（2026-11-22）

- 第 586 条已构建 99 个方法的树。目标作用域校验开始时剩约 6.1 MB，
  第 56 号成员前降至 451,160 字节。日志确认该次校验逐个重新扣除已持有
  的树存储，校验 scratch 另计。普通和分阶段模块路径现在在同一位置
  核对目标作用域，复用记录打印已有的精确树身份借用和持有额度。
  检查器峰值及工作仍计入记录，所有作用域及名字检查继续执行。
- 20 项定向 CTest 通过，含借用额度、模块、类及导出运行对照。前 639 条
  的 595 份源码及各自两类位置表逐字节一致，589 份 mjs 通过语法检查。
  第 586 条是唯一诊断变化。目标校验通过后，计数打印在方法 3855528 的
  `PlanBindingInitializers` 触发 `TreePrintError::kResourceLimit`。
  证据见 `ordered-560-639/586-inflate2/` 的 `enclosure.log`、
  `tests-borrowed.log`、`borrowed-comparison.log` 和 `print-probe.log`。

## 第 586 条的变量投影与导出容量（2026-11-22）

- `func_main_0` 的 5,749 节点变量图在扩容完成后继续扣除已释放的旧
  缓冲区。按同一接口归还确已释放的旧容量，诊断中任务遍历结束时的
  在用计费从 4,242,534 降至 2,350,026 字节。保留旧、新缓冲区的
  同时存在峰值。已预付容量的输入保留原有准入契约。
- 活跃性、可观察需求和稀疏值状态共用有序的稀疏位图。
  `func_main_0` 的首轮需求原在记录 58,729 条事实、耗用约 2.4 MB
  时达到限额。现完整求得，峰值 988,805 字节，保留结果 1,493 字节。
  `inflate$2` 的 299,626 个值状态也已建立。规范程序点只存原绑定的
  转发去处，原消费点的执行守卫继续由值域求解校验。
- 模块导出解码仍受导出额度和记录余量约束。调用返回后，只保留
  实际导出表容量。第 586 条该表计费 600 字节，原固定保留 16 MiB。
  两项新回归在原基线均失败。27 项定向 CTest 通过。
  前 639 条中 595 份完整源码及其两类位置表逐字节一致，589 份 mjs
  通过语法检查。第 586 条是唯一诊断变化。
- 计数打印通过 `func_main_0` 并推进到第 93 个方法 `inflate$2` 的
  联合值域求解。变量图、初始化输入及值状态均已构建，进入求解时余量
  1,280,456 字节，下一笔 2,609,680 字节申请被拒。记录在打印前仍为
  读取阶段的整个方法族报告扣除 23,575,718 字节，并保留随后构建的
  方法树报告。后续应核对两阶段之间实际转交的所有权及存活容量。
  证据见 `ordered-560-639/586-projection/` 的 `flow.log`、
  `growth.log`、`dense.log`、`packed-debug.log`、`baseline-tests.log`、
  `tests-canonical.log`、`prefix-comparison.log`、
  `canonical-diagnostic.log` 和 `owners.log`。

## 第 586 条的完成依赖索引与函数族校验内存（2026-11-22）

- 值域、初始化和完成边共用的求解器改用有界 32 位依赖索引。正常、
  异常和用户代码副作用仍按原来的完成条件激活。`inflate$2` 的依赖表
  申请从 26,587,800 降至 13,293,900 字节。200、201、400 和 800 跳
  的不可执行异常路径变体验证了准入和结果，反向重排程序点仍保持原结论。
  同一容量测试在旧求解器失败。该规则适用于共用求解器的所有图，前提是
  每个内部索引可表示，转换时检查上界。
- 函数族词法封闭和写入校验在各自的输入额度内完成，只返回标量结果。
  构建阶段继续累计其工作量，进入后续阶段时仅保留原有输入和结果的计费。
  第 586 条打印可用额度从 22,964,136 增至 39,669,091 字节。默认额度下
  已通过求解器前置数组，剩余 12,996,742 字节时被依赖表申请拒绝。
- 对照诊断在扩大打印额度时走完 99 个方法，计数打印峰值从 94,293,630
  降至 69,271,498 字节。两次诊断版正式打印生成的 1,303,878 字节源码
  逐字节一致，产物标记为完整的非可执行源文本。正式构建继续使用原记录
  与单方法限制。前 639 条
  的 595 份完整源码及两类位置表逐字节一致，589 份 mjs 通过语法检查，
  仅第 586 条诊断变化。32 项定向 CTest 通过。端到端的剩余差额还需核对
  读取阶段和方法树构建的临时所有者。测量显示 99 棵方法树的累积构建报告
  为 64,708,192 字节，应确认其中实际转入打印的部分。
- 证据见 `ordered-560-639/586-family-storage/` 的 `final.jsonl`、
  `plus72.jsonl`、`compact/plus48.jsonl`、`family-accounts.log`、
  `baseline-compact-test.log`、`diagnostic-source-comparison.json`、`tests-final-built.log` 和
  `comparison-source-final.log`。

## 第 586 条的构建内存交接与运行验证（2026-11-22）

- 普通和分阶段的方法树构建共用现有的树容量测量。99 个方法在语义校验前
  累积计费 35,051,160 字节，最终语法树容量合计 16,020,344 字节。后续
  方法只保留转交的树和校验产物的计费，构建期间仍受原额度约束。第 586 条
  打印可用额度由 39,669,091 增至 58,699,907 字节。
- 记录消耗文件函数族后归还解码体、工作图和普通方法独占的输入容量。捕获
  产物、异常证明及可能被后续阶段共享的所有者保留计费。普通与带 catch 的
  子函数夹具验证了读取报告边界。第 586 条可用额度增至 74,580,063 字节，
  在默认限额下生成 99 个方法的 1,303,878 字节源码，与扩大打印额度的
  诊断输出逐字节一致。
- 前 639 条中 596 份源码标记完整，590 份 mjs 通过语法检查。原 595 份
  源码及两类位置表逐字节一致，位置表比较只证明现有产物一致。第 586 条
  的两类位置表均为空。42 项定向 CTest 通过。
- 实际执行产物时，`deflate` 在 `tr_static_init` 给没有局部声明的
  `$value19` 写入，命中模块中的同名 `const` 并抛出 TypeError。该记录
  已解除资源拒绝，语义验收仍待完成。语法阶段发现 `for` 初始化前缀
  无法形成声明后移除了迁移位置的声明，原声明已在更早的事务中省略。
  `inflate_fast` 的 `$value74` 和 `$value94` 也经过了相同路径。仅隔离
  第一处错误后，Node 行为验证在 `$value74` 处触发 ReferenceError。
  临时恢复原声明的程序仍触发了投影不变量，须让候选分析和最终打印
  共同消费实际的声明位置。
- 后续定向检查第 640 至 719 条得到
  77 份完整源码和三条路线拒绝。最早是第 687 条（3900664），方法 3900934
  的数组初始化证明在 PC 44 的长度读取后要求下一步到 PC 98，原始正常
  路径先经过 PC 48 的词法读取，因此报告 `kOrder`。处理顺序仍以第 586 条
  的运行错误为先。
- 证据见 `ordered-560-639/586-tree-lifetimes/` 的 `baseline.log`、
  `assembly.jsonl`、`handoff.jsonl`、`prefix-comparison.log`、
  `tests-validation.log` 和 `pako-runtime.log`，排查见相邻 `586-binding/`
  的 `trace-two.log`、`isolated-runtime-probe.log` 和
  `ordered-640-719/687-array-order/typed-route.log`。

## 循环声明组在语义改写完成后提交（2026-11-22）

- 第 586 条的事务跟踪显示，存储合并撤销了 `for` 声明组中的后置声明，
  仍保留对应的赋值或求值。语法阶段因此把前面的声明改成表达式，却已无
  原位置的声明。缺失的单元可能让写入误命中外层同名绑定，也可能直接
  触发未解析引用。本风险适用于任何使声明组成员变回必需执行表达式的
  改写，包括合并存储和只保留右侧求值。
- 普通声明位置继续由共同的定义、支配和引用事实推导。原生 `for`
  声明位置在值与存储改写完成后选定，使用实际省略和声明撤销后的投影
  查验声明所有权、初始化与名称解析，通过后才提交迁移。若尾部必须保留
  表达式，独立的外层声明仍供赋值使用。语法输出记录同一投影的后缀位置，
  单独发布该索引无需重建流事实。
- 同一作用域或拆分块、正反语句编号、合并到外层存储或循环内存储共八种
  变体用 JS 参考比较执行顺序与异常点。删除局部声明的变体均能检出对
  外层同名常量的误写。整组循环源码夹具验证 284 份源码、14,116 项
  行为对照和 76 项故障变体。该迁移仍依赖现有的绑定生命周期和捕获证明，
  尚无新增的可写逃逸闭包跨轮迁移证据。
- 前 639 条复跑仍有 596 份完整源码，590 份 mjs 通过语法检查。564 份
  源码及全部两类位置表逐字节一致，32 份源码因声明与存储投影改变。
  第 586 条的 Pako 通过 24 项独立 zlib 压缩、解压互操作检查。旧版
  第 135 条 BaseEvent 的移除监听和第 216 条 CSMD5Utils 的摘要计算
  同样因缺少局部声明抛错，新输出均通过行为对照。第 584 条的行列查询
  在新旧输出上通过对照。其余 28 份变化未逐一执行。
- 55 项定向 CTest 中 53 项通过。旧版也在 `instruction_positions.h:97`
  未通过 `snapshot_optional_test`，其依赖的源码检查未运行。第 687 条
  在当前构建上仍返回 `ArrayInitializationError::kOrder`。证据见
  `ordered-560-639/586-loop-transaction/` 下的 `transitions.log`、
  `sealed-comparison.log`、`changed.txt`、`prior-record-runtime.log`、
  `sealed-tests.log` 和 `following-687.jsonl`。

## 区分数组展开游标和构造后的长度读取（2026-11-22）

- 第 687 条 Mutex（3900664）的方法 3900934 把 PC 98 的业务读取
  `array.length` 归入 PC 39 展开的构造序列，错误地要求它与 PC 44
  的游标长度读取连续。PC 98 的真实用途是决定是否等待 `Promise.all`。
  同一数组身份和属性名无法证明相同的构造归属。
- 展开规划沿共同 SSA 身份及增量链归集每个游标的用途，用同一分类区分
  构造索引和语言值观察。只用于值观察的长度链留给原有表达式计划，由
  分配完成支配检查和完整求值/异常顺序检查约束。同时作为索引和语言值
  使用的游标仍须通过私有性核对，内部展开结果也继续受该约束。分析
  额外扫描一次使用表，按操作索引归集，时间与操作及使用数线性相关。
- 新原生用例覆盖同块与拆块、直接引用与拷贝、长度递增后观察，独立核验
  拒绝伪造所有权、构造中途观察和游标混用。未被观察的余留游标继续走
  原有顺序证明，本次验证边界是实际用于语言值的读取。真实 Mutex 和同一
  ABC 导出的 `deferred` 通过五组 FIFO/锁状态对照及迭代器抛错时不入队的
  检查。Pako 的 24 项 zlib 互操作仍通过。
- 当前基线与候选的前 719 条按实体对照，完整源码由 673 增至 674，
  新增仅第 687 条。原 673 份源码及两类位置表逐字节一致，668 份 mjs
  通过 Node 语法检查。25 项定向 CTest 中 24 项通过，`literal_plan_test`
  在基线和当前均在 1139 行的挂起操作反例失败。第 703 条为后续记录，
  方法 3907424 仍有求值规划拒绝。证据见
  `ordered-640-719/687-array-order/` 的 `head-comparison.log`、
  `final-runtime.log`、`related-tests.log` 和 `baseline-literal.log`。

## 第 703 条的带 TDZ 检查读取与字面量归属（2026-11-22）

- Upload 的方法 3907424 已将 PC 405 的词法读取配到 PC 409 的命名检查，
  并选为 PC 415 的字面量嵌套操作数。求值校验对已配对的捕获读取只识别
  独立根或者调用组合，拒绝该归属。仅让初步校验接受临时方案后，末端
  覆盖检查仍把该读取视为未访问。两处都由同一条带检查的读取触发。
- 再让独立验证记录该读取的嵌套覆盖，临时诊断推进至树构建，PC 409
  拒绝于 `kExpressionOwnership`。现有块发射仍以根或调用组合处理
  检查事件。需要让求值校验、覆盖和树发射消费同一个经证实的表达式归属，
  并核对原有的异常位置和快照。
- 定位见 `ordered-640-719/703-evaluation/` 的 `trace.log`、
  `nested-probe.jsonl` 和 `coverage-probe.jsonl`。
- 现由同一带检查读取归属供求值和树发射使用。字面量继续独立验证消费者、
  事件顺序和异常状态，并通过现有索引保留捕获读取的检查成员。普通及嵌套
  表达式共用一份读取构建，两条原始指令映射到同一个表达式。只有独立根在
  检查位置发射语句。树校验同时核对嵌套检查的实际表达式及原异常作用域，
  无需创建第二份计划或遍历表。
- 新原生回归覆盖对象字段、索引数组元素、数组展开，每类均有直接读取
  和寄存器拷贝变体。旧校验在第一个回归中返回 `kOwnership`，现有组合
  全部通过，也拒绝伪造消费者和替换检查读取的树突变。六份输出在 Node
  中执行 80 项已初始化、TDZ 及迭代器抛错对照。锁定编译器的默认与 O0
  共十份可恢复变体通过 240 项行为对照。两个带计算键的变体在基线和
  当前均于 `kLiteralOrder` 拒绝。另有调用初始化前闭包的整记录探针
  在父方法的树结构校验处拒绝，未将其计入成功变体。
- 第 703 条完整导出。在 Node 用平台与依赖替身执行五项检查，覆盖
  缓存目录读取、文件写入错误、上传调用同步抛出及异步拒绝、上传回调。
  前 719 条对照由 674 增至 675 份完整源码，既有 674 份源码和两类位置表
  逐字节一致，669 份 mjs 通过语法检查。38 项定向 CTest 中 37 项通过，
  `literal_plan_test` 仍在基线已有的 1139 行失败。新增证据见
  `final-upload-runtime.log`、`literal-runtime.log`、
  `compiled-runtime.log`、`pinned-baseline.log`、
  `new-test-baseline.log` 和 `related-tests.log`。

## 第 710 条的显式属性键转换（2026-11-22）

- AxiosHeaders（3909877）入口方法 3910391 的 PC 91 和 PC 103 已通过
  `CALLRUNTIME_TOPROPERTYKEY_PREF_NONE` 语义提升，两处成功时更新累加器，
  异常携带各自转换前的状态进入 PC 205。两次键分别来自 `Symbol.iterator`
  和 `Symbol.toStringTag`，各有独立的全局 `Symbol` 读取。普通和异常 SSA
  共用同一条规则。
  锁定运行时保留字符串、Symbol 和数字输入，其余输入用字符串偏好转换。
  测试覆盖 NaN、负零、Infinity、整数直通和内部 Hole 的保守处理。
- 指令语义提升后的首个拒绝是类成员投影 `ClassInitializerError::kFlow`。PC 139 创建
  具名方法之前，PC 133 安装计算键方法。具名成员已被认领，计算键成员
  在现行定义表中没有归属，产生同一类的效果链断点。O0 和默认优化的
  混合成员样例复现同一检查。计算键方法、getter 和类字段样例均观察到
  显式转换，对照的对象成员和普通赋值样例在消费处做隐式键处理。
- 共性方案需要把单次键求值和对应的成员安装分别绑定到原始事件，并共同
  验证键的别名、同名覆盖、异常路径及函数名和 descriptor。锁定编译器在
  类分配前算键，成员在分配后安装。Node 对照覆盖转换顺序、原异常身份、
  属性覆盖和字段求值时机，也确认原生静态 `prototype` 键抛出时不会继续
  求值后续键。后续证明必须考虑原类安装失败与预计算键的顺序。
- Release 前 719 条定向记录仍有 675 份完整源码，既有源码、入口位置表和
  方法位置表逐字节一致。仅第 710 条的拒绝原因推进。10 项定向 CTest、
  SDK `misc_evidence` 和构造的属性键 ISA 样例校验通过。更新了默认优化
  `array_pattern` 样例的过时回执，对照与当前构建均完整发布该样例。
  `class_initializer_file_test` 在去掉本次指令提升的对照及当前构建均在
  第 395 行失败。证据见
  `ordered-640-719/710-header/` 的 `lifted-instructions.jsonl`、`trace.log`、
  `lifted719-comparison.json`、`property-key-matrix/`。完整源码仍待恢复。

### 计算键成员的安装归属

- 类的计算键方法、getter 和 setter 记录实际键操作数，并复用具名成员的
  接收者、方法身份、定义顺序和未逃逸证明。同一指令安装的 getter/setter
  共用一个键操作数。类安装已通过效果链验证，转换本身仍在原位置。
  未知计算键可与同一类的具名键相撞。即使原型由两次独立读取获得，也保留
  影响属性顺序的原始写入。普通对象的名称设置有不同运行时条件。
- 第 710 条的计算键方法 PC 133 和 getter PC 162 均通过原类成员投影，
  推进到类 PC 107 的
  `ClassContextError::kComputedKey`。默认优化及 O0 的模块顶层和函数内
  混合成员样例到达同一拒绝。记录及嵌套类报错均保留该类型原因。
  还需证明源码 `[expr]` 接管原转换的次数、顺序和异常出口，并处理同一
  转换结果被多处使用的情况。实编译类字段另有初始化环境和定义语义。
- `extends` 的反例在两个优化级别都先调用计算键，再执行 `DefineClass`。
  锁定 Ark 运行时在 `DefineClass` 查父类 `prototype` 并验证继承。实测
  Node v25.7.0 也先计算键，JavaScriptCore 按规范先验证继承和读取原型。
  键表达式有副作用时，仅用 Node 对照会漏掉这个顺序差异。
  证据见 `property-key-matrix/heritage-{node,jsc}.jsonl` 和
  [ECMAScript 2025 ClassDefinitionEvaluation](https://tc39.es/ecma262/2025/multipage/ecmascript-language-functions-and-classes.html#sec-runtime-semantics-classdefinitionevaluation)。
- 定向前 719 条仍有 675 份完整源码，源码及两类位置表逐字节一致，
  仅第 710 条的拒绝推进。10 项定向 CTest 和 SDK ISA 样例校验通过，
  覆盖计算键方法、getter、setter、
  同一键的双访问器、篡改键操作数，以及跨原型别名的覆盖反例。证据见
  `ordered-640-719/710-header/members-final719-comparison.json` 和
  同目录下的 `members-verified-trace.log`、`property-key-matrix/`。

### 显式类键转换的输入和执行顺序

- 类成员投影复用 SSA 身份和成功支配索引，批量核对显式键转换的输入与
  唯一可观察消费。透明复制和同一身份的 phi 不增加消费数。正常边的
  执行顺序按成员安装顺序逐项核对，直到类创建。普通分支与其内部效果
  仍保留在原图；提前返回、乱序、多次消费及混合隐式键不会获得整类序列证明。
- 分阶段图保留每个转换的成功 Commit 和实际异常目标。普通图没有这项
  分阶段证据，采用环境清理投影的入口需由原始清理证明补齐。实际第 710 条
  得到 PC 91→133 和 PC 103→162 的键对应，两个转换依次成功后到达 PC 107。
  当前入口采用普通清理投影，原始两处异常均到 PC 205。证据见
  `ordered-640-719/710-header/key-phases-trace.log` 和 `lifted-instructions.jsonl`。
- 默认优化与 O0 的实编译混合成员样例均通过同一序列证明。定向测试还覆盖
  控制分支中的效果、循环中的两次键求值和分阶段捕获边，检查 200/201 和
  400/800 个类的工作量。前 719 条定向回执完全一致，675 份完整源码及两类
  位置表逐字节一致。证据见 `key-phases719-comparison.json` 及
  `property-key-matrix/key-phases-*-trace.log`。
- 源码仍需绑定计算键表达式及其前置求值、词法查找和异常快照，验证
  `[expr]` 在继承、类安装及捕获语境中的放置。交错的多类键准备序列
  暂无统一的源码放置证明。当前记录保持 `ClassContextError::kComputedKey`。

### 在原类表达式中恢复计算成员键

- 第 710 条 AxiosHeaders（3909877）完整生成源码。PC 91 和 PC 103 的转换
  以原有输入进入 `[Symbol.iterator]()` 和 `get [Symbol.toStringTag]()`。
  计算键和安装继续各自持有原始消费与顺序证据。方法头借用创建者的源码作用域
  和输出位置，类名规划在该阶段检查新增内层绑定是否遮蔽原引用。入口的环境
  清理元数据仍记录 PC 205、207、208、210。
- 共性是先执行键转换、后安装成员的字节码，与原生类的计算键表达式之间的
  放置证明。求值计划复用通用的连续效果区间和跨块内联，快照分析在类创建处
  枚举键子树。复制、纯拆块和循环共用该证明；两个键之间的可观察断点拒绝
  合并，伪造键消费者拒绝通过独立校验。计算方法、getter、setter 共用同一
  路径。可能触发可观察继承检查、可能写到静态 `prototype`、一个转换供两
  个访问器共享、分阶段异常快照尚未证明可按该语法恢复。
- Release 定向前 719 条完整源码由 675 增至 676，仅第 710 条清单有变化，原
  675 份源码和两类位置文件逐字节一致。14 项定向 CTest、3 项 SDK ISA 测试
  通过。O0 和默认优化的独立探针对照计算键转换次数、异常身份、成员碰撞和
  描述符；AxiosHeaders 输出通过 Node 语法检查。证据见
  `ordered-640-719/710-header/key-print-final719-comparison.json`。
- 随后按实体偏移定向检查第 720–759 条，34 份完整源码，最早失败为第 739 条
  utils（3918599）。临时追踪将族结构拒绝定位到 merge（3919163）的实参快照，
  输出目的地没有该快照形式要求的宿主绑定。PC 10 的 `getunmappedargs` 前有
  PC 0 的环境创建和 PC 4、8 的词法槽写入。后续需核对这些初始化与严格模式
  原生 `arguments` 的可观察性，保留实参改写和作用域逃逸反例。现场见
  `ordered-720-759/739-binding-trace.log`、`739-merge-instructions.jsonl`。

### 私有词法初始化后的原生实参快照

- 第 739 条 utils（3918599）完整生成源码。`merge` 的 PC 4、8 写入已验证为
  该调用入口分配的私有词法槽。原生快照沿用原有唯一正常前缀和参数身份证明，
  直接复用词法槽归属，保留词法访问的位置。构建按证书中的操作定位快照，
  操作数验证在映射的快照处重放一次，各阶段免去全表达式扫描和立即重算。
- 共性覆盖捕获接收者、`new.target` 和普通局部槽。单测验证纯拆块及读写组合，
  拒绝缺少所有者、来自外层的槽、附带回调或抛错效果以及改写后的参数值。
  默认优化和 O0 的实编译普通函数与构造器版本通过 24 项 Node 对照，覆盖
  空实参、额外实参、改写参数后快照的值与身份、捕获接收者及构造调用。
- Release 定向前 759 条完整源码由 710 增至 711，仅第 739 条清单改变。原
  710 份源码和两类位置文件逐字节一致，8 项 CTest 通过。用六份实际反编译
  模块联接 `utils` 与 `AxiosHeaders`，在 Node 验证合并、大小写折叠、
  专用 header 访问器、迭代和对象标记。证据见 `ordered-720-759/` 下的
  `native-arguments759-comparison.json` 和 `739-arguments-matrix/`。

### 静态初始化器中的嵌套类准备

- 按顺序下一条失败为第 741 条 AltBeacon（3920352）。入口 PC 37 调用的
  静态初始化器 3920677 在 PC 16 创建 `Builder`，PC 33 安装静态属性。
  临时追踪确认最早叶子为 `FamilyCreationCheck::kClassNestedPreparation`，
  外层将其归入 `ClassSelfInitializationError::kScope`。基类和派生类的实编译
  探针在 O0 与默认优化下复现同一叶子，见 `741-record-trace.log` 和
  `741-static-class-matrix/`。
- 需要把静态初始化器、普通方法和构造器中的嵌套类接入同一准备与绑定顺序。
  现有 `CreatorClasses` 已发现实际创建位置。准备应先沿真实创建边收集后代
  捕获及写入需求，再按外层的具体环境绑定与发布，保留类名初始化、继承异常
  和静态属性提交的相对顺序。第 741 条仍拒绝。

### 嵌套类的捕获需求和原始可见域

- 真实类创建边现与普通闭包边一起参加 class-self 捕获证明。准备工作栈沿创建
  位置读入构造器、字面量成员和独立安装的成员，按后代到创建者的顺序将捕获
  需求交给共同 `PlanFamilyCells`。转发槽沿真实相对环境解析，校验证书记录嵌套
  创建边，并核对每个成员根完整且唯一。多个证明消费者借用一次核验的类清单。
- 第 741 条的原始证明和作用域证明均通过。`Builder.build` 的一次真实外层类
  读取经两处捕获传递，涵盖七个方法所有者和入口公开提交。当前拒绝位于初始化器
  3920677 的 PC 16，对应 `kClassCompletion`。仍需把准备结果交给静态
  初始化器的源码树，绑定嵌套类方法并复验异常、作用域和属性提交。
- 默认 O2 与 O0 探针覆盖基类、派生类、多层类创建、同名局部与独立外部绑定、
  计算方法和 getter 内闭包，共 10 个作用域证明。另有两份嵌套类自身带静态
  初始化的反例，继续保留该额外调用的证明要求。20 项定向 CTest 通过。
  Release 前 759 条仍有 711 份完整源码，源码及两类位置文件逐字节一致，
  变化仅见于 741、743 的拒绝证据。见 `ordered-720-759/` 下的
  `nested-class-scope759-comparison.json` 和 `741-nested-scope-ctest.log`。

### 静态初始化器源码树的嵌套类创建

- 草稿曾把所有成员根的捕获需求交给最外层 `BuildDemandedCellPlan`。
  嵌套成员根的创建操作属于它的直接创建者，在另一个图里使用该操作编号
  会触发存储检查，编号碰巧重合时也无法证明位置相同。按已经核验的父创建
  关系划分，直接根由外层规划，后代继续复用 `PlanFamilyCells` 沿真实创建边
  回传需求。这适用于多级创建和多个同级创建，也保留同名不同槽的区分。
- 初始化器根在原创建操作上消费已核验的 `CreatorClasses` 布局，通过已有
  求值与表达式树路径产生 `ClassExpr`。验证逐一核对创建位置、布局和继承
  操作数是否存在，且草稿的类表达式数与清单一致。草稿没有发布权限。
- O0/O2 各验证基类、派生类、多级创建、独立外部绑定与同名局部、计算方法和
  getter 内闭包、两个同级类，共 12 个草稿。另有两份嵌套类自身带静态初始化
  的样例继续拒绝，缺少其初始化调用的顺序与异常证明。20 项定向 CTest 通过。
- Release 前 759 条仍有 711 份完整源码，既有源码及两类位置文件逐字节一致。
  只有第 741 条 `AltBeacon` 和第 743 条 `Beacon` 的拒绝证据改变，两条现均
  通过初始化器草稿验证。还需为成员体分配最终所有者、绑定捕获，再核验继承、
  异常和静态属性提交后才能发布。见 `ordered-720-759/` 下的
  `nested-class-ast759-comparison.json` 和 `741-static-draft-ctest.log`。

### 嵌套类存储绑定和外层源码作用域

- 读取到源码绑定之间原先只保留直接函数族。现在延迟类保留同一批已读的嵌套
  计划与实际创建边。先自内向外合并捕获需求，再用公共 `BindCreatorClasses`
  按每个成员的直接创建者绑定并复核根存储，读取阶段据已保留的证明交给源码
  绑定。保持图、作用域证明和语法所有者分开，未附着后代布局的输入仍拒绝构树。
- 第 741 条 `AltBeacon` 已走到实际 `FinishCreatorClasses`，通过初始化器草稿
  与外层 `ClassExpr` 的对应检查，建立类内作用域证书。该步骤同样适用于同级
  多类、多级创建、计算访问器和外层绑定转发。已初始化外部绑定的 O0/O2 探针
  均绑定正确外部符号。相反，初始化前的读在 Node 抛出 `ReferenceError`，两份
  ABC 均保持 `kCaptureEnclosure`。嵌套类自身带静态初始化的额外调用仍待证明。
- O0/O2 共验证 14 份初始化器草稿和外层绑定、2 份 TDZ 拒绝、2 份额外静态
  初始化拒绝，20 项定向 CTest 通过。另对普通类方法创建捕获外层类名的内层类
  做 O0/O2 探针，两份均在 `kClassCaptureRequirements` 停止。该路线也需要
  在成员构树前交付后代需求与所有者范围，见 `741-static-class-matrix/` 的
  `direct-member-class-O0` 和 `direct-member-class-O2`。
- Release 前 759 条仍有 711 份完整源码，清单、已有源码及两类位置文件逐字节
  一致。当前还需给成员树分配最终所有者，并在各自捕获完成后验证类及静态属性
  的发射。证据见 `ordered-720-759/` 的 `741-nested-scope-seal-lldb.log`、
  `nested-class-enclosure759-comparison.json` 和 `741-nested-enclosure-ctest.log`。

### 嵌套成员构树和静态字段发布

- 第 741 条 `AltBeacon` 和第 743 条 `Beacon` 完整输出。先按实际创建边
  自底向上累计成员函数数量，再按函数族与同级成员顺序分配不相交范围。
  原始图和捕获编号保持在各自的分析命名空间。已绑定的成员用普通函数族
  构树，最终由外层类一次性核验完整所有者覆盖，避免对每个祖先重复走子树。
- 捕获验证、源码绑定分析与类名规划共同区分自身声明的类名和从外层捕获的
  类名。后者的名字解析沿实际捕获目标追溯到声明处。初始化器沿用已有自有
  `prototype` 读取证明。已验证结果未使用的编译器读随类构造投影处理，
  使类表达式可以直接作为静态字段值，保留继承求值和字段定义的先后关系。
- O0/O2 共 18 份正常样例通过 Node 源码差分，覆盖基类、派生类、深层闭包、
  同级类、无捕获分支、变量转发、访问器和计算键。派生类额外验证抛错的继承
  getter。2 份 TDZ 和 2 份嵌套类自身静态初始化的样例仍留缺。实际两个
  导出模块在 Node 联接复验，未完成的 `Identifier` 以调用即抛错的占位模块
  隔离，探针未调用它。检查 `Builder` 的属性描述符、继承关系、构建结果和
  `super` 查找接收者，保留原指令对缺失父原型属性的抛错行为。
- 8/32/128/200/201 个同级创建的规模样例完整输出。原实现的 128 层链可
  击穿线程栈，LLDB 定位于重复的类成员构树帧。共享构树与打印入口检查实际
  线程栈余量，为一次非递归调用和异常回退保留 256 KiB。200/201 层输入在
  本机返回资源拒绝，同一个 ABC 中后续同级类 record 仍完整。极深链仍需
  将同步成员构造改成显式工作栈才能继续恢复。
- Release 前 759 条由 711 份完整增至 713，原 711 份源码及两类位置文件
  逐字节一致。两个新增模块已通过语法检查，输出仍标记为未联接的语言源码，
  方法位置表为 `partial_methods`。27 项定向 CTest 通过。证据位于
  `ordered-720-759/` 的 `nested-class-verified759-comparison.json`、
  `741-owner-verified-ctest.log`、`741-owner-final-integration.log` 和 `741-owner-scale/`。
- 下一条为第 742 条 `AltBeaconParser`。构造器 3920953 的 PC 37 是
  `ldsuperbyname`，树语义拒绝 `kSuperReceiver`。O0/O2 的小样例均重现。
  构造器在 `super()` 返回后先写入 `this.first`，然后调用 `super.read`。
  后续需核对成功构造的接收者身份如何传给 `super` 属性读及调用。探针见
  `742-super-receiver-matrix/`。

## 第 742 条的派生接收者与 super 写入顺序（2026-11-22）

- `AltBeaconParser` 构造器 3920953 的命名和计算属性读写共用同一接收者校验。
  `InputAt` 核对原操作数与树表达式的对应，构造器流程在 `super()` 成功后
  证明初始化，词法捕获由函数族验证闭合。原属性校验重复限制接收者来源，
  使已经证明的 `super()` 返回值仍被拒绝。更新后适用于实际收到该接收者的
  所有读写，也覆盖保留成员接收者的调用。
- 锁定 ISA 确认 PC 25 和 73 是 `stsuperbyname`。之后出现的 RHS 顺序拒绝
  源于把保留新分配身份的义务当成顺序屏障。RHS 校验复用公共效果表的
  `Ordering()`。源码合同排除 VM 资源失败，未逃逸的单纯分配不观察
  `super` 查找顺序。保留 RHS 子表达式的执行及位置证明，并独立核对
  对象展开、原型变更和属性键转换的附加效果。仍拒绝未证明初始化的接收者，
  以及可能执行回调、迭代器、有副作用的键转换或未知 RHS 的写入。含真实
  效果的 RHS 需要单独证明暂存后仍保留原始求值位置。
- 固定编译器 O0/O2 共 16 份正例通过 240 项 Node 行为对照，14 份反例仍拒绝，
  两份替换 `super` 查找基对象的错误输出被检出。正例包含命名和计算属性读写、
  方法调用、父构造器返回替代对象、展开调用、异常处理和只含静态属性的
  嵌套字面量。派生构造器中捕获 `super` 的箭头两种编译配置仍在上游表达式
  规划阶段拒绝，需要补词法接收者与闭包表达式的发布证明。
- Release 前 759 条完整输出由 713 增至 714，新增仅第 742 条。原 713 份
  源码和两类位置表逐字节一致。第 742 条通过 Node 语法检查，替换两个依赖
  模块后通过 6 项接收者、顺序、异常身份与 `fromScanData` 行为探针。
  定向 CTest 17/19 通过。`derived_cells_source_test` 和
  `unguarded_derived_cells_source_test` 均在基线与修复后重现同一变异
  正则断言失败。证据见 `ordered-720-759/` 中的 `super-rhs759-comparison.json`、
  `742-record-oracle.log`、`742-super-final-ctest.log` 与 `742-baseline-derived-cells-*.log`。
- 下一条为第 746 条 `BeaconParser`，方法 3924592 的 PC 2268 在决定区内
  报树放置拒绝。前 759 条之外的全量与 RSS 验收保持暂停。

## 第 746 条的短路条件与局部 catch 快照（2026-11-22）

- `BeaconParser.fromScanData`（3924592）在 PC 2264 的决定区右侧，
  PC 2268 的属性读可能跳到同一个 handler 2463。原构树只允许在右侧发射
  共享快照组，尽管求值计划已在原 Before 边界为此次抛错生成局部快照，
  `TreeEdgeFlow` 也已能按原异常边、槽和操作数验证该快照。现在构树在惰性
  右侧消费同一份保存范围，局部和共享保存都用同一套发射与验证。没有扩大
  异常作用域或把其他根移入右侧，仍由校验器证明保存状态、执行次数和顺序。
- 固定 SDK O0/O2 的 32 组编译变体全部输出，其中旧构建有 28 组在
  `kCatchStaging` 拒绝。3,840 项 Node 差分覆盖 `&&`、`||`、否定、
  嵌套与多段谓词、getter、成员调用、同步与 await 后的异常快照。
  原生变体覆盖寄存器拷贝、拆块、双槽和 200/201/400/800 规模，并拒绝
  把保存移出短路右侧、交换顺序或写错槽。只允许表达式的决定区仍拒绝
  有实际控制要求的语句；用语句前缀表示的决定区继续独立核对。
- Release 前 759 条完整输出从 714 增至 715，新增仅第 746 条，原 714 份
  源码和两类位置表逐字节一致。新增模块通过 Node 语法检查，替换四个依赖
  模块的探针覆盖无 PDU、命中短路、允许或拒绝溢出、两种 getter 异常，
  共六个场景。方法位置表仍为 `partial_methods`。证据在
  `ordered-720-759/746-decision/` 的 `baseline.json`、`comparison759.json`、
  `compiled-differential.log`、`record-probe.log`、`phased-final-native.log` 和
  `final-ctest.log`。
- 定向 CTest 通过 27/29。`decision_prefix_test` 的求值计划失败和
  `decision_selection_prefix_test` 的 800 节点资源拒绝在同版本基线复现。
  旧 `phased_shared_decision_refusal_test` 中的局部快照用例现验证完整
  构树及打印，语句归属反例继续验证原拒绝。
- 下一条为第 747 条 `Identifier`，方法 3925673 在表达式树阶段仍拒绝。
  本轮验证范围为定向记录和测试，广域验收保持暂停。

## 第 747 条的基类构造器入口接收者（2026-11-22）

- `Identifier`（3925267）构造器 3925673 在 PC 49 的
  `throw.ifsupernotcorrectcall` 进入表达式构建。复核锁定 ISA 后，
  PC 41 加载 `undefined`，PC 42 是对入口接收者的严格相等比较。
  PC 49 检查仅可在入口接收者为 `undefined` 时执行。类创建判定无继承，
  锁定 Ark 的 `JSFunction::Construct` 在进入基类方法体前分配并注入对象。
- 正常流程在现有接收者检查机制内复用这一前提。通过实际操作数识别 SSA
  入口接收者，保留已证明冗余的检查的原始位置锚点。函数族核对原指令来源和
  效果，树语义校验复核当前操作数并保留原有捕获证明。声明参数、同一寄存器
  被覆盖后的值及要求尚未初始化的检查仍保守拒绝。异常保护区内的此类检查
  还需把入口事实接到原始异常流的相位证明。派生与箭头沿用各自的生命周期证明。
- 原生用例在三个受支持的 ISA 配置验证 12 个正例和 36 个反例，覆盖条件
  分支、拆块及多次 SSA 复制。`Identifier` 的真实输出通过 Node 语法检查和
  7 项运行探针，包括空参数原异常、派生实例、两次属性写入的接收者与顺序、
  setter 抛错优先于空参数检查及字节转换。定向 CTest 19/21 通过，另两项在
  第 742 条确认的 `derived_cells` 变异断言处重现基线失败。
- Release 前 759 条完整输出由 715 增至 716，新增仅第 747 条，前 715 份
  源码与两类位置表逐字节一致。本段还有 9 条仅结构、34 条待解决的
  CommonJS 模块上下文失败。按记录顺序，最早待解决的是第 590 条
  `protobufjs/index`（3859069）。证据在 `ordered-720-759/747-expression/`
  的 `comparison759.json`、`record-probe.log` 和 `final-ctest.log`。

## 第 590 条的 CommonJS 入口（2026-11-22）

- `protobufjs/index`（3859069）原先在 record 上下文拒绝，入口方法 3859185
  和它创建的包装函数未进入恢复。带 `isCommonjs` 且没有 ESM 模块表的合并
  record 使用共同的函数族管线，按锁定 VM 的 `EcmaVM::CJSExecution` 传递
  `exports`、`require`、`module`、`__filename`、`__dirname`，保留原字节码中
  `Reflect.apply` 的查找、调用、参数数组和包装函数接收者。宿主负责模块路径
  解析与缓存。产物后缀为 `.cjs`。
- 共性缺口在入口所有权。普通读取曾默认每个函数所有者都有创建指令，异常
  路线独立维护入口描述。两条路线现共享 `FunctionOccurrence`，区分宿主入口
  和实际创建点，并保留 ESM 自身的模块槽初始化。CommonJS 接入按元数据和
  VM 调用约定校验，支持常规及异常控制流、嵌套函数及捕获。若直接调用会
  改变可观察的外层入口接收者或函数对象，保留帧拒绝。混合 ESM/CommonJS
  元数据仍拒绝。位置表沿用部分覆盖协议；本次未为 `.cjs` 添加完整方法映射。
- Release 前 759 条由 716 增至 744 条完整，9 条仅结构，6 条在进入各自的
  方法体后保留诊断。原 716 份源码及各自两类位置表逐字节一致。新增 28 份
  `.cjs` 均通过 Node 语法检查。第 590 条通过真实 Node 加载器加受控依赖的
  运行探针，两条源码 CLI 的文本一致。实编译四组 O0/O2 样本验证五个实参、
  原始 `exports`、`this`、重绑定、闭包、分离调用及异常；替换 `Reflect.apply`
  的 getter 验证外层查找异常先于包装函数执行。定向 CTest 7/7。
- 按顺序下一条为第 591 条 `protobufjs/src/common`（3859213），方法 3859306
  已进入字面量求值计划，当前诊断为 `LiteralError::kObserved`。证据在
  `ordered-720-759/590-commonjs/` 的 `owner759-comparison.json`、
  `record-oracle.log`、`final-ctest.log`、`next591.json` 以及
  `ordered-720-759/591-literal/instructions.jsonl`。本轮证据范围为前 759 条和定向测试。

## 第 591 条的共享字面量值（2026-11-22）

- `protobufjs/src/common`（3859213）的方法 3859306 在 PC 121 创建对象，
  PC 160 将它写入 `Duration`，PC 188 将同一值写入 `Timestamp`。原字面量
  求值计划试图把该对象嵌入第一处写入，第二处观察因此触发
  `LiteralError::kObserved`。探针在 `ordered-720-759/591-literal/trace-detail591.log`。
- 普通和异常流程共享同一字面量规划。候选表达式有多个实际消费者时，保留
  该值的原始求值和受影响对象的写入位置。已有独立读取校验负责排除身份
  复制、调用接收者和已证明冗余的检查。向外层传播写入需求只走一次反向扫描，
  每次规划至多重建一次。源码发布仍证明完成前不可观察，以及每次赋值更新
  已存在的可写自有数据属性。数组索引形式若缺少等价的源码存储表示，保留
  `kLiteralStagedStorage` 拒绝；实编译对象嵌入数组的两个样本确认了该边界。
- 定向实编译源验收覆盖四组 O0/O2。样本含跨两个字面量的共享值、父字面量
  嵌套、单个值在同一字面量的三次使用，以及 `catch` 保留的值与异常身份。
  运行差分核对属性顺序与描述符、原型 setter、成功和抛错路径。200、201、402
  个共享初始化的独立样本完整导出并逐一验证引用身份。定向 CTest 6/7；
  `literal_plan_test` 第 1139 行的伪造挂起断言在本次和原实现均失败。
- Release 前 759 条由 744 增至 745 条完整，9 条仅结构，5 条保留诊断。
  原 744 份源码与两类位置表逐字节一致。真实 `common.cjs` 通过 Node
  语法及运行探针，包括 `Duration` 的变更通过同一对象反映到 `Timestamp`。
  证据在 `ordered-720-759/591-literal/` 的 `proved759-comparison.json`、
  `record-oracle.log`、`final-ctest.log`、`prechange-ctest.log` 和 `scale/results.json`。
- 下一条是第 606 条 `protobufjs/src/parse`（3864126）。方法 3864358 在
  PC 77 的词法读取触发 `TreeCensusError::kOrphanExpression`，原始指令证据在
  `ordered-720-759/606-census/instructions.jsonl`。全量验收仍待执行。

## 第 606 条的字面量操作数保存（2026-11-22）

- `protobufjs/src/parse`（3864126）的方法 3864358 在 PC 89 调用解析首个
  编号，并在 PC 94 写入数组。无 `to` 时，同一个值还要作为区间上界。
  求值计划把 PC 89 的保存归给首个数组元素。字面量构树只生成了临时变量
  读取，遗漏了保存本身，PC 77 的词法读取随其调用成为无归属表达式。
- 字面量键和值复用调用参数的原始 `UseId` 降低机制。普通操作数、原位
  初始化和真实边复制分别校验。原位保存必须匹配实际消费者、原表达式和
  已证明的私有存储，边复制仍由原有 phi 与边对应证明约束。回归覆盖普通
  数组、命名对象字段及直接调用对照。带 `try` 的编译变体仍有原有
  `TreeSemanticError::kOperator` 拒绝，动态计算键在字面量命名证明另有缺口。
- 三组 O0/O2 实编译样本完成 128 项 Node 差分，核对相同引用、短路、
  getter 与调用顺序、接收者及异常身份。四个数组和命名字段样本在修复前
  均重现无归属表达式。实际 `parse.cjs` 在受控 tokenizer 和依赖下验证
  数字及名称保留项、扩展范围、边界与错误中止。定向 CTest 18/19，
  `snapshot_optional_test` 的指令位置断言在同版本旧实现复现。
- Release 前 759 条由 745 增至 746 条完整，9 条仅结构，4 条保留诊断。
  原 745 份源码及两类位置表逐字节一致。证据位于 `ordered-720-759/606-census/`
  的 `trace.log`、`use759-comparison.json`、`record-oracle.log`、
  `final-ctest.log` 和 `old-snapshot-assert.log`。
- 下一条为第 609 条 `protobufjs/src/root`（3866651），方法 3866882 当前
  触发 `ExpressionError::kBinding`。原始指令位于
  `ordered-720-759/609-expression/instructions.jsonl`。

## 第 609 条的函数自身绑定（2026-11-22）

- `protobufjs/src/root` 的 `load` 从当前帧取得函数对象，经过寄存器复制，
  在 PC 120 把它和接收者传给 `asPromise`。绑定计划原先只为显式帧函数读取
  提供自身绑定，遗漏了作为普通操作数保留的帧函数入口。第 612 条
  `protobufjs/src/rpc/service` 的 `rpcCall` 有同一类委托，也随之恢复。
- 绑定计划让两类读取共享不可变的函数自身符号。ABI 验证检查真实帧槽存在，
  操作数验证检查源码读取确实指向当前函数拥有的符号。绑定在函数创建时建立，
  保留函数身份及现有命名策略。只服务于原生 `super()` 的内部构造器操作数
  继续使用原有协议。该方案适用于能证明实际帧入口和自身绑定归属的读取。
- O0/O2 实编译样本覆盖普通委托、条件合流、闭包捕获、异常路径、异步等待
  和递归构造。可变外层绑定的对照仍能读到替换后的值。200、201、402 次读取
  的样本逐次验证了对象身份。O0 生成器变体通过运行探针，O2 变体仍在原有
  的函数发布阶段报 `FunctionEmitError`。定向 CTest 13/13 通过。
- Release 前 759 条由 746 增至 748 条完整，9 条仅结构，2 条保留诊断。
  原 746 份源码及两类位置表逐字节一致。两份新源码均通过 Node 语法检查
  和受控依赖运行探针，核对属性替换后的函数身份、接收者与回调行为。
  证据位于 `ordered-720-759/609-expression/` 的 `self759-comparison.json`、
  `record-oracle.log`、`rpc-record-oracle.log`、`final-ctest.log`、
  `general-self-ctest.log` 和 `scale/results.json`。
- 下一条为第 613 条 `protobufjs/src/service`（3867890），方法 3868096 在
  PC 91 保留调用引用诊断。全量验收仍待执行。

## 第 613 条的嵌套操作数保存（2026-11-22）

- `Service.create`（3868096）在 PC 55 取出 `lcFirst`，PC 71 读取并保存方法，
  PC 91 调用原函数。保存已经归到内层 `resolve().name` 参数树。计划以前只在
  直接兄弟操作数之间合并保存的事件区间，导致已经可以按原顺序表达的外层
  getter 留在语句位置。
- 普通求值规划沿现有操作数归属合成保存区间，在未满足的成员引用处恢复无
  缺口的顺序。独立验证仍检查保存的首次读取、先前操作数的唯一消费以及每段
  事件首尾；撤回保存时按同一归属更新受影响的外层操作数，每个节点至多访问
  一次。适用范围受普通路径的区间证明约束。跨区域和不同异常处理路径仍由
  原有分阶段证明负责。
- O0/O2 实编译测试在两个基线配置复现拒绝，修复后覆盖多层命名访问、计算键、
  前置参数、循环复用和异常控制。384 次 Node 差分包含
  getter 替换、接收者、键转换、非可调用值和原始异常身份。200、201、402
  个调用的规模样本全部运行通过，整条定向导出分别约 104、102、207 毫秒。
  定向 CTest 13/13。真实 `service.cjs` 的运行探针验证方法身份、查找顺序、
  RPC 参数和异常中止。
- Release 前 759 条由 748 增至 749 条完整，9 条仅结构，1 条保留诊断。
  原 748 组位置表及其中 747 份源码逐字节一致。`CSMD5Utils.mjs` 的差异
  只出现在生成的变量编号，两个版本各通过 105 组 Node MD5 整串和增量对照。
  证据位于 `ordered-720-759/613-call-reference/` 的 `final759-comparison.json`、
  `final-record-oracle.log`、`final-ctest.log` 和 `scale/results.json`。
- 下一条为第 614 条 `protobufjs/src/tokenize`（3868320）。方法 3868527
  在 PC 820 保留成员引用诊断，参数路径包含 `ToNumeric` 和 `inc`。
  指令和诊断位于 `ordered-720-759/614-call-reference/`。

## 第 614 条的赋值操作数与快照（2026-11-22）

- `protobufjs/src/tokenize`（3868320）的方法 3868527 已为 PC 803/807 的后置
  更新生成证明。首次拒绝发生在 PC 913 的 `substring`，其参数包含 PC 909
  的词法写入。快照校验只沿 SSA 值的定义查找操作数，遗漏了返回原值的赋值
  表达式。回退撤销后置更新后，才出现 PC 820 的成员引用拒绝。
- 快照的使用遍历、区间合成、撤回和独立验证均读取公共 `EvaluationProducer`
  提供的操作数归属。值的首次可用性仍由原 SSA 身份证明，已规划的赋值则
  按实际 `UseId` 保留副作用。任何没有获得原赋值证明的写入仍单独处理，
  包括一个带提前退出的循环变体，其成员调用仍遭拒绝。
- O0/O2 实编译回归覆盖闭包词法写入、属性 setter、条件重用以及同一方法内
  的循环后置更新。360 次 Node 差分核对参数写入、getter 替换、接收者、循环
  新旧值和异常顺序。200、201、402 个写入的样本均完整导出并运行，整条定向
  导出约 96、92、232 毫秒。定向 CTest 16/16。实际 `tokenize.cjs` 通过
  标记、转义、注释、出错行号和与已恢复 `parse.cjs` 的联动探针。
- Release 前 759 条为 750 条完整、9 条仅结构，先前 749 份源码及其两类
  位置表逐字节一致。第 760–799 条的新实测为 34 条完整、6 条保留诊断，
  按顺序最早的是第 786 条 `@ohos/crypto-js/src/main/js/crypto-js`
  （3941995），方法 3946163 在 PC 864 报 `EvaluationShapeError`。
- 证据位于 `ordered-720-759/614-call-reference/` 的 `attempt.log`、
  `final759-comparison.json`、`record-oracle.log`、`final-ctest.log` 和
  `scale/results.json`，以及 `ordered-760-799/first40/manifest.json`。

## 第 786 条入口对象访问器（2026-11-22）

- `@ohos/crypto-js`（3941995）的模块入口在 PC 864 创建 getter，并于
  PC 872 安装。函数族已经发现对象描述符与方法归属，普通 ESM 入口构树
  遗漏了这份证据。普通脚本入口具有相同缺口，O0/O2 的两种入口均复现。
- 常量解析共用对象键和名称绑定。普通 ESM 与脚本入口传递各自已准备的
  对象描述符和安装点，复用现有函数族的安装顺序、键、捕获和最终树流校验。
  已经走完整函数族构树的入口继续使用同一机制。动态计算键、交错效果
  与 `super` 仍取决于原有的成员发现和对象安装证明。
- 实编译入口样例核对 getter/setter 配对、覆盖、只读属性、属性顺序、
  接收者、闭包状态及原始异常。相关 CTest 15/15，含访问器及构树的
  200/201/400/800 规模检查。修正一处既有测试的键类型，使其能编译。
  真实 `crypto-js.mjs` 在受控导入下通过 140 组摘要/HMAC 对照及编码验证。
- Release 前 799 条由 784 增至 785 条完整，9 条仅结构，5 条保留诊断。
  原 784 份完整源码及其两类位置表逐字节一致。证据位于
  `ordered-760-799/786-evaluation-shape/` 的 `final799-comparison.json`、
  `final-ctest.log` 和 `record-oracle.log`。
- 下一条为第 790 条 `@ohos/protobuf_format/src/main/ets/Util`（3955173）。
  方法 3955857 的 PC 26 给第一个捕获参数选择空数组默认值，ABI 校验
  保留 `cell_parameter_default` 诊断。指令及回执见 `ordered-760-799/790-abi/`。

## 第 790 条捕获参数的空聚合默认值（2026-11-22）

- `@ohos/protobuf_format/src/main/ets/Util`（3955173）的
  `resolveFieldType`（3955857）在 PC 26 选择默认分支，PC 28 创建空数组，
  后续将新值提交到闭包捕获的参数槽。私有参数初始化分析能识别捕获读取和
  函数创建，缺少新聚合值的来源，导致 ABI 保留默认值拒绝。
- 空数组和空对象共用现有的默认分支、参数槽初始化、分配值仅由原写入
  消费以及异常出口对应证明。来源记录保留类型化的分配种类，签名、剩余
  方法体和调用流分别复核原指令与输出种类。ISA 中无抛出与仅有分配失败
  两种形式均经原有出口校验。已有外层读取、普通默认值和默认闭包可继续
  使用各自的来源证明。
- DevEco O0/O2 独立样本覆盖空数组、空对象、多个捕获参数以及与独立默认
  函数并存，运行对比验证每次调用的分配身份、捕获状态、参数缺省、显式
  `undefined`、`null` 和 ABI 长度。原实现拒绝该样本。原生测试覆盖
  副本、拆块与 1/200/201/400/800 个参数初始化，并拒绝篡改分配种类。
  相关 CTest 17/17。实际导出的 `Util.mjs` 在受控依赖下通过 Node 验证，
  包括默认数组身份、显式 `null` 的异常、ABI 长度和嵌套字段遍历。
- 带内容的 `[1]` 在 O0/O2 均仍需证明缓冲内容的初始化。默认闭包引用更早
  参数在 O0/O2 均仍报签名结构拒绝，需进一步证明签名中的绑定与捕获。
- Release 前 799 条有 786 条完整、9 条仅结构、4 条保留诊断。
  与上一轮相比新增第 790 条，原 785 份完整源码及两类位置表逐字节一致。
  证据位于 `ordered-760-799/790-abi/` 的 `final799-comparison.json`、
  `final-ctest.log`、`final-regression-red.log` 和 `final-record-oracle.log`。
  下一条为第 792 条 `@ohos/protobufjs/src/main/ets/3rd_party/bytebuffer`
  （3956114），首个诊断在方法 3956432 的 PC 821，原因为
  `CallReferenceError::kNotInline`。

## 第 792 条赋值结果的成功路径（2026-11-22）

- `@ohos/protobufjs/src/main/ets/3rd_party/bytebuffer`（3956114）的
  `writeBitSet`（3956432）最初为 PC 821 的调用保留了成员读取和参数中的
  后置自增。PC 951 的 offset 写入和 PC 961 的长度计算位于互斥分支，
  赋值结果调查却因两者共享 RHS 而提议折叠写入。该提议无法放置，重试
  撤销了已成立的后置更新，最终把 PC 803 的 getter 留到独立语句中。
- 公共赋值候选检查写入是否在消费点前成功完成。普通操作数使用其实际
  位置，phi 输入使用其原始入边，异常阶段使用 Commit 的可用性。
  跨块候选按需共享一次现有效果顺序索引，单次提议查询为常数时间。
  赋值执行次数、效果顺序、计算键和异常状态继续由原规划和独立验证负责。
- DevEco O0/O2 基线均复现了互斥分支、汇合旁路、`switch` 和 setter
  失败走 `catch` 时的成员调用拒绝。修复后与原源码完成 360 组运行
  差分，包含同路径的合法赋值折叠、getter 和计算键、转换时替换方法、
  接收者以及原始异常身份。200/201/400/800 个分支写入同方法的样本均
  正常反编译并执行，定向导出墙钟约 0.26/0.25/0.52/1.11 秒。
  把后置更新结果保留到返回的数组字面量，O0/O2 仍可能触发同名的成员
  引用拒绝，那里没有互斥赋值提议，需继续证明字面量的值归属与更新顺序。
- 实际 `bytebuffer.mjs` 通过 Node 语法检查。受控 Long 导入下，
  `writeBitSet` 验证 150 组字节和往返结果，另核对 getter、接收者、
  偏移和中止。定向 CTest 16/19，三个失败在同版本旧实现、相同断言处
  复现，分别为 `phase_reference_test`、`eager_snapshot_test` 和其源码测试。
- Release 前 799 条有 787 条完整、9 条仅结构、3 条保留诊断。原有
  786 条全部仍完整，两类位置表逐字节一致，其中 778 份源码逐字节一致。
  另外 8 份涉及赋值、临时变量或更新表达式的打印变化，均通过语法检查。
  Pako 通过 189 组基线及 Node zlib 对照，HTML 解析器通过 35 组基线
  对照，另外六份变化完成源码差异复核。
- 回执和测试位于 `ordered-760-799/792-call-reference/`，见
  `trace2.log`、`final799-comparison.json`、`ctest-verified.log`、
  `baseline-ctest.log`、`final-record-oracle.log`、`drift-oracle.log` 和
  `scale/results.json`。下一条为第 793 条
  `@ohos/protobufjs/src/main/ets/dist/protobuf`（3959988），方法 3961559
  在 PC 646 保留异常控制区的所有权诊断。

## 第 793 条异常控制区的共享续接（2026-11-22）

- `@ohos/protobufjs/src/main/ets/dist/protobuf`（3959988）的
  方法 3961559 原在 PC 646 拒绝。该区域既可从 `switch` 的多个匹配边
  直接进入，也可由 PC 580 的较早区域贯穿进入。异常控制投影具备原始边和
  两个自然循环，原有结构化放置给同一续接安排了两个所有者。
- 异常控制在遇到归属冲突时，将已发现的循环和原始投影交给公共前向
  规划器。前向区域和转移由独立校验核对，源码树用原边、原 try 端口或
  循环头保留来源。不可达阶段对应的控制节点只参与证据覆盖，不发射源码。
  已有的原生单次迭代转换仍需单独证明与此布局的组合。
- O0/O2 实编译用例完成 1,792 组行为对照，覆盖多入口贯穿、局部 catch、
  getter、回调异常及普通循环。补充矩阵覆盖计算 case、字面量 case 和外层
  catch，共 4,224 组行为对照。20/200/201/400/800 个同组 case 的语料
  各完成 704 组比较，定向导出墙钟约 0.02/0.09/0.08/0.16/0.34 秒。
  CTest 18/20。两个 `for_of_forwarding` 测试均失败于原有的第 201 行
  转发变异断言，该断言发生在调用异常控制规划前。
- 真实第 793 条已通过控制归属和绑定寿命检查，当前在表达式所有权拒绝。
  PC 448 的阶段传输要求其输入已投影成选择表达式，前向区域暂未保留
  该表达式的局部结构。临时保留原分支的探针随后在 `for…in` 处到了
  枚举准备位置与循环包装位置的词法归属检查。两处均有独立实编译复现，
  需要让前向区域与已有的选择和枚举所有者组合。
- 前 799 条实测为 787 条完整、9 条仅结构、3 条保留诊断。原 787 份
  完整源码及两类位置表全部逐字节一致。证据目录
  `ordered-760-799/793-control-ownership/` 包含 `final799-comparison.json`、
  `final-ctest.log`、`fixture-oracles.log`、`expression-trace.log`、
  `statement-trace.log` 和 `boundary-results.json`。

## 第 793 条前向布局的选择与枚举归属（2026-11-22）

- 前向控制布局保留原分支和汇合边赋值。求值计划在该布局下保持相同的
  语句所有权，表达式组合不会再次把这些边提议为条件表达式。储存谓词的
  O0/O2 实编译样本从表达式所有权拒绝恢复，属性读取和数值转换异常仍
  发生在原路径。把前向布局内独立的选择区嵌回表达式仍缺共同结构证明。
- 原生迭代的构建和校验都先遍历标签块，再继续标签之后的语句。只在已有
  协议证明确认取下一项的顺序、且获取和循环包装落在同一非标签作用域时
  确立原生循环的父级。普通边和 catch 区域保留独立校验。枚举耗尽由精确
  的原始边归属，包括相邻的落空路径。同 payload 转发的 handler 证明
  同时覆盖该 handler 的前向控制节点。
- 23/23 定向 CTest 通过。四个实编译样本在 O0/O2 通过 17,696 组
  Node 行为对照，覆盖局部 catch、共享续接、普通循环、保存的选择结果、
  枚举 break、空 RHS、Proxy 枚举和可抛属性读取。更换为 `for…of`
  的前向组合仍拒绝，O0 在放置阶段，O2 在来源校验阶段，保留复现。
- 前 799 条实测仍为 787 条完整、9 条仅结构、3 条保留诊断。原 787 份
  完整源码和两类位置表逐字节一致。方法 3961559 通过既有拒绝点后，第 793
  条推进到方法 3963015 的 PC 50。该方法读取 `addChild`，在参数内构造
  `OneOf` 并写入计算属性，再调用之前读取的成员。独立闭包的 O2 复现
  同一 PC 和调用引用错误，直接参数、普通 RHS 和动态键变体也拒绝。
  命名属性赋值、先赋值再读取成员的对照均完整。
- 证据位于 `ordered-760-799/793-control-ownership/` 的
  `native-final799-comparison.json`、`native-final-ctest.log`、
  `3963015-names.txt` 和 `3963015-fixtures.json`。

## 第 793 条计算属性赋值的结果组合（2026-11-22）

- 普通计算属性赋值在读取 base/key 后求值 RHS，随后在原写入操作中完成
  键转换和 Set。原先的 shape 将 RHS 一律物化，误把键转换建模为 RHS
  之前的边界。现由共同求值计划检查原赋值结果的消费、效果顺序、可用性
  和异常对应，涵盖成员调用、条件和其他原有赋值结果位置。独立赋值仍
  使用原来的物化输出，计算 `super` 写入保留原接收者和 RHS 约束。
- 定向 CTest 11/11，含计算存储、构造与调用组合、效果倒序变异以及
  `super` 写入。实编译 O0/O2 的赋值回归通过 896 组行为对照，覆盖构造
  器调用、动态键求值、键转换、setter、原成员接收者及异常。共享值同时
  充当键和 RHS 的样本仍拒绝，涉及现有赋值结果观察计数。
- 前 799 条仍为 787 条完整、9 条仅结构、3 条保留诊断。781 份完整源码
  逐字节一致，六份调整了赋值结果的内联和临时变量布局，均通过语法检查。
  全部 787 份的两类位置表逐字节一致。方法 3963015 通过，记录首个拒绝
  推进到方法 3964079 的 PC 156。
- 独立 O0/O2 复现表明，构造器或普通调用内的两个布尔选择与外层已读取的
  成员引用组合时仍拒绝。零项或一项选择、先求值选择再读取外层成员、
  以及无外层成员调用的对照均完整。下一步核对选择、嵌套求值和外层
  Reference 的共同安排。最新证据为 `computed-sealed799-comparison.json`、
  `computed-sealed-ctest.log`、`3964079-variants.json` 和
  `compose-constructor-reference-O*.abc`。

## 第 793 条成员引用的上游选择（2026-11-22）

- 方法 3964079 的两个布尔参数各由连续选择形成。引用区间此前登记了
  直接进入参数的选择，却遗漏了先产生 phi、再驱动后续谓词的选择。
  统一的引用依赖索引现在将已登记选择的精确消费位置接入现有求值依赖，
  沿同一依赖到达引用的求值根。区间仍独立复核原始边、消费顺序、可用性
  和可观察效果，构建和校验共用选择归属条件。
- O0/O2 的 1、2、3、6 项选择嵌套于普通调用和构造器，合计通过
  5,184 组 Node 对照，覆盖 getter 替换外层成员、接收者、副作用顺序、
  非可调用值和中途异常。原布尔样本的两种编译布局全部恢复，56,000 组
  行为对照通过。20/100/200/201/400 项选择全部导出，单次定向墙钟
  最高约 0.11 秒。CTest 16/17，`logical_reference_routes_test` 的宽
  字面量测试在本提交前同样停于第 93 行的路线数断言。
- 前 799 条仍为 787 条完整、9 条仅结构、3 条保留诊断。与上一提交相比，
  原 787 份完整源码及两类位置表均逐字节一致。方法 3964079 通过；
  第 793 条当前首个拒绝为方法 3962119 的 PC 62。在数组尚未完成时，
  分配被绑定到第一条 indexed own 定义的操作数；该阶段尚未证实数组能
  作为一个字面量组合。独立实编译复现要求数组内部存在先求值、后重复
  读取的元素输入，预先求值输入的对照可完整导出。
- 证据位于 `ordered-760-799/793-control-ownership/multiple-selections/`
  的 `first799-comparison.json`、`logical-route-final-ctest.log`、
  `control-unit-run.log`、`scale/results.json` 和 `captured-pair.js`。

## 第 793 条私有数组的元素求值归属（2026-11-22）

- 分阶段的 indexed own 定义属于已验证的私有数组构造。共享值的求值
  规划保留数组分配的构造归属，避免把首次内部 base 读取作为源码快照
  消费。原元素表达式已内联到私有写入时，现有延迟构造证明可将该表达式
  保留在原求值位置，并在最后一个定义完成时用同一份值构造原生数组。
  校验重新核对精确的 RHS 发生位置、原求值顺序、完成前不可观察及
  最后提交时的可用性。元素采用数组字面量的 own 定义语义。
- 将私有数组先存入变量或直接交给无成员引用的调用，两种 O0/O2 复现
  均恢复。96 组 Node 对照覆盖 getter 顺序、中途异常、多个循环轮次和
  原型链下标 setter。真实方法 3962119 已通过 PC 62 的构造证明，
  当前在 PC 106 的 `push` 引用拒绝；它要求数组元素与此前读取的
  成员共同拥有一个求值区间。保护该数组的 catch 变体在操作数校验
  仍有单独缺口。
- 定向 CTest 23/24，历史宽字面量路线断言与基线相同。前 799 条
  仍为 787 条完整、9 条仅结构、3 条保留诊断。原 787 份完整源码和
  两类位置表逐字节一致。证据位于 `multiple-selections/` 下的
  `array799-comparison.json`、`array-final-ctest.log`、
  `retained-array-red.log`、`actual-restored.json` 和
  `captured-pair-O2-retained-trace.log`。

## 第 793 条的成员引用与私有数组共用求值区间（2026-11-22）

- 第 793 条 protobuf（3959988）已完整输出。方法 3962119 在 PC 56
  读取成员，PC 62 起构造参数数组，PC 106 消费原成员引用。此前单独
  延迟数组会把元素求值与成员读取分到两个区间，无法证明源码中的调用
  顺序。现有成员引用和字面量的区间证明也接受没有条件选择的路径。
  从原成员读取到最外层调用，只在同一条唯一入口链上组合有明确归属的
  原始操作数。独立校验重新证明连续的副作用顺序、原接收者以及私有
  定义的精确消费位置。候选区间按执行位置排序，互不重叠的区间只遍历一次。
- 同一机制覆盖单个成员调用、连续调用和嵌套成员调用。O0/O2 的
  328 组 Node 对照包含 getter 更换已读取的成员、原型下标 setter、
  多轮循环和不同抛错点。先求数组后读取成员的变体产生不同轨迹。
  100、200、201、400 个独立调用的 O2 样例均输出源码并通过结果对照。
  `try/catch` 样例仍在独立的树语义校验阶段拒绝，需要补齐异常路径上的
  求值归属。当前入口使用已有 staged indexed 字面量证明，其他私有
  构造可以复用区间检查，其发现和异常边接入待验证。
- 前 799 条定向回归由 787 条完整增到 788 条，其余 9 条仅结构、
  2 条保留诊断。原 787 份源码、入口位置表和方法位置表逐字节一致，
  protobuf.mjs 通过 Node 语法检查。定向 CTest 23/24，余下为基线
  已有的宽字面量路线断言。证据位于 `multiple-selections/` 下的
  `linear-array799-comparison.json`、`linear-final-ctest.log` 和
  `member-catch-review-O0/`、`member-catch-review-O2/`。
  下一条待处理为第 795 条词法捕获（3965397）。

## 第 795 条分阶段闭包的私有初始化（2026-11-22）

- 第 795 条 `sax`（3965397）的父方法 3965523 在 PC 58 创建子方法
  3966167，PC 155 才初始化它捕获的槽 15。分阶段子方法在 PC 27
  有不带守卫的读取。父方法尾端的实际 handler 使该闭包走分阶段捕获
  校验，旧证明只在模块入口核对后续初始化前的可观察动作。
- 复用分阶段模块捕获已有的可观察边界检查，供普通闭包使用。每个方法
  共用一次从本地环境分配成功边出发的可达性遍历和已有的初始化支配
  区间。只有成功 Store Commit 支配所有可能观察点，才满足早创建闭包
  的读取前提。模块发布继续核对同步模块所有权及实际槽位。真实 TDZ、
  捕获身份、每次环境激活和全族写入仍由原有证明负责。当前把不同分配的
  观察点合并检查，早期无关副作用仍可能使此证明保守拒绝。普通闭包
  优先保留已有的延迟声明证据，避免已完成源码的声明位置变化。
- O0/O2 的互递归闭包原先同样拒绝，现在均完整输出。源码对照覆盖
  块作用域、逃逸后调用、异常身份和再次抛出、以及真实提前读取触发的
  `ReferenceError`，共 128 组。原生模块样例还验证提早回调和缺少模块
  发布资格时不能使用该证明。200、201、400、800 指令规模验证包括拆块，
  18 项定向 Release CTest 全部通过。前 799 条仍为 788 条完整、9 条
  仅结构、2 条保留诊断，原 788 份源码和两类位置表逐字节一致。
- 真实 `sax` 已通过捕获绑定，首个拒绝推进到方法 3966167 的 PC 622。
  该指令是 `for…in` 的推进事件，原异常边进入 PC 800 的实际 handler。
  O0/O2 的最小 `try { for (const key in object) visit(key); } catch (…)`
  同样得到 `ForInError::kCatchState`。后续要核对原推进异常边与原生循环
  的 catch 状态及快照对应。catch 读取最近一次成功绑定的键时，另一个
  O0/O2 样例更早在 `kKeyBinding` 拒绝。Node 对照观测到首次推进异常时
  上一键为空，第二次推进及首轮循环体异常时上一键为首键。证据位于
  `ordered-760-799/795-capture/` 的 `stable799-comparison.json`、
  `stable-ctest.log`、`prefix-scale.log`、`mutual-caught-O{0,2}-{red,green}/`
  和 `enumeration-observers.log`。

### 原生 for…in 的获取与推进异常

- 第 795 条 `sax` 已完整输出。方法 3966167 的 PC 611 获取枚举器，
  异常经 PC 616 的内部 handler 在 PC 620 重抛，进入 PC 800 的外层
  handler。PC 622 的推进直接进入同一外层 handler。原生循环分别核对
  获取和推进的原始异常出口，共用已验证的同值重抛证明，保留外层
  `catch`。被移除的内部作用域使用统一的最近保留父作用域查询。
- 循环体的异常边可以传递受成功键绑定支配的值，推进抛错及枚举耗尽
  仍不能读取本次键。被移除的已初始化守卫和纯数字转换共用异常排除
  证明。另一个 O0/O2 样例在 `catch` 读取上一键，需要跨隐式事件
  保存或恢复状态，当前仍在 `kCatchState` 拒绝。具有可观察动作的
  中间 handler 或不同有效异常目标需要自己的源码放置证明。
- 16 项定向 Release CTest 全部通过。O0/O2 的 112 组 Node 对照覆盖
  RHS 调用和 getter、捕获闭包、继承键、`continue`、`break`，以及获取、
  首次或后续推进和循环体抛错时的异常身份及顺序。前 799 条由 788 条
  完整增至 789 条，9 条仅结构，1 条保留诊断。原 788 份源码和两类
  位置表逐字节一致，`sax.cjs` 通过 Node 语法检查。证据位于
  `795-capture/for-in799-comparison.json` 和 `for-in-final-ctest.log`。
- 下一条是第 798 条 `js2xml`（3966981）。方法 3967532 的 PC 200
  是枚举耗尽后的 `ldfalse`，表达式已构建但源码树没有消费者。
  `798-tree-census/case-early-success.js` 在 O0/O2 均复现，包含过滤键、
  多个提前返回和枚举耗尽尾部。只有 `switch` 提前退出的对照样例完整。

## 第 798 条原生枚举耗尽后的控制归属（2026-11-22）

- `js2xml` 方法 3967532 的枚举耗尽边和循环体提前退出边有不同后继。
  控制计划已给耗尽边分配 PC 200 的 `ldfalse` 和 PC 201 的返回，原生
  `for…in` 的源码放置遗漏了这条边独占的控制段。现在从已证明的分支
  归属读取该段，沿用原生循环的外层标记块承载耗尽动作，提前退出跳过它，
  原循环的外部后继仍按控制计划放置。独立验证检查控制段的归属、原始
  边复制顺序和跳转目标。
- 适用条件是控制计划已证明耗尽分支独占一段后继，且提前退出应绕过
  该段。条件、`switch` 或自然空枚举都使用同一规则。只有共同后继的
  枚举保持原有放置。`for…of` 使用同一源码放置方式，其提前退出涉及的
  迭代器关闭和异常优先级由各自证明负责。验证覆盖了嵌套枚举、枚举与
  迭代器组合的既有样例，以及普通 `switch` 提前退出的对照。
- Release 定向 CTest 通过 16 项。O0/O2 枚举源码测试通过 680 次 Node
  轨迹对照，其中 480 次为新增样例，覆盖无键、多个提前成功分支、
  继承键过滤、`continue`、自然耗尽，以及 getter 和 Proxy 抛出的异常
  身份及其顺序。前 799 条定向批次为 789 条完整、9 条仅结构、1 条拒绝。
  789 份已完整源码及两类位置表逐字节一致，清单仅第 798 条诊断变化。
  证据位于 `798-tree-census/exhaustion799-comparison.json` 和
  `798-tree-census/exhaustion-final-ctest.log`。
- 第 798 条已通过原 PC 200 的控制归属验证，记录仍拒绝。后续阻塞在
  方法 3967420 的 PC 501，诊断为 `CallReferenceError::kNotInline`，
  成员引用受 `TemporaryReason::kCrossRegionValue` 约束。

### 枚举键复制与耗尽边赋值

- `js2xml` 已完整输出。方法 3967420 的 PC 471 将已绑定的枚举键复制到
  回调参数。条件表达式发现原先把这条已归属原生循环的纯复制当成分支
  内的独立求值，使 PC 501 的调用无法保留 PC 406 的成员引用。现在条件
  分支、嵌套路径及调用前缀复用原生循环的归属证明。适用条件是已有协议
  归属且操作可安全消去其独立求值，真实获取、推进、分支和异常仍由原
  控制与效果证明负责。节点编号、回调参数位置和属性名不参与判断。
- 随后方法 3967504 的枚举耗尽边 40 有非空 phi 复制，并与显式 `break`
  共用后继。已有的耗尽标记块也承载这类边赋值，显式退出保留自己的复制
  并跳过该标记块内的耗尽复制。独立树流校验以原始入边核对赋值顺序、
  位置和提前退出目标，沿用 `for…of` 已验证的同类源码放置方式。
- O0/O2 Node 对照通过 1,200 次，其中新增 520 次，覆盖命名和计算成员、
  getter、接收者、条件改写成员观察时机、保护体、空枚举、一个或两个
  提前退出、自然耗尽和异常身份。原 `key_break.abc` 通过两种 CLI 入口
  的 112 次对照。带真实 TDZ 的条件分支探针 `cap0011` 仍在调用引用处
  拒绝，其试验计划能发现分支，但还未完成 checked read 归属的发布证明。
- 前 799 条定向复扫为 790 条完整、9 条仅结构。原 789 份源码及两类位置
  表逐字节一致，清单仅变化第 798 条。`js2xml.mjs` 通过 Node 语法检查。
  用同一 ABC 导出的两个依赖在 Node 中运行了紧凑、展开、属性回调、异常
  身份和空输入探针。证据目录为 `798-tree-census/pc501/`，包含
  `complete799-comparison.json`、`js2xml-runtime.log` 和回归测试日志。
- 当前构建的 21 项定向 CTest 通过。扩展测试中的 6 项 `for…of` 转发变异在
  已有 `for_of_iteration_test.cc:201`
  断言失败，旧 `for_of_draft_test` 二进制可复现。固定编译集使用当前
  Release 工具直接运行，49 个测试方法有 4 个样本失败，分别是
  `nested_nullish_arguments` 和 `argument_selection_trees` 的两种配置。
  这四份清单与耗尽复制修复前的二进制一致，样本均没有 `for…in`。
- 第 800–839 条 Release 定向扫描为 37 条完整、3 条拒绝。下一条是第
  801 条 `xml2js`（3968140）。方法 3968355 的 PC 77 `ldhole` 经复制到
  PC 80 `throw.undefinedifholewithname`，在生成 Value IR 前被拒绝。
  `ordered-800-839/hole-read.js` 的 API 12 O0/O2 样例复现相同的
  `SemanticProofError::kInternalValue` 和 `InternalValueReason::kHole`。

## 第 801 条确定触发的 TDZ 守卫（2026-11-22）

- `xml2js` 方法 3968355 的 PC 77 装载 `Hole`，PC 80 的命名守卫只有
  抛出 `ReferenceError` 的结果。原流程对普通函数拒绝 `Hole` 操作数，
  对带处理器的函数则在后续 Hole 协议校验中拒绝。普通入口保留具体输入
  事实，函数族用它请求已有相位路径重新证明。
- 相位路径在原始 SSA 上用共同值域求解器证明命名守卫的输入确定为 `Hole`，
  随后仅移除该指令的正常 Commit 边，保留原 PC、诊断字符串和异常派发。
  SSA 在变更后重建一次，后续树和验证共用原生 `NamedTdzExpr` 的名称及
  来源检查。透明复制、所有可达输入均为 Hole 的 phi 和不同控制位置使用
  同一判据。混合值域和动态诊断寄存器仍走原有验证。证明批量处理原始图中
  已确定的守卫，尚未重新发现因可达性收窄才变得确定的守卫。
- 12 项定向 CTest 通过。API 12/24 的 O0/O2 实编译样本对照 576 次，
  覆盖传播、选中或跳过 `switch` 分支、循环、闭包、嵌套 `catch` 和
  `finally`，以及与需要在运行时检查的捕获绑定共存。替换全局
  `ReferenceError` 验证抛出原生异常，确定失败的守卫保留诊断名称。
  样例另核对来源已独立证明的捕获绑定可能使用生成名称。
- API 12 的另一组嵌套 `finally` 样例里，原 ABC 把展开的清理调用放进
  `catch` 保护区，清理自身抛错时会先被捕获并触发后续清理。按锁定 ISA
  对该样例所用指令解释，O0/O2 的 20 条轨迹与生成源码一致。该案例与直接
  执行配对 JS 的清理抛错轨迹有差异，证据见 `cleanup-bytecode-oracle.log`，
  未使用 Ark 设备执行。
- 100、200、201、400、800 个可达守卫的单方法样例全部完整输出，3 次运行
  墙钟中位数为 17.57、28.34、28.49、51.91、98.50 ms。Node 逐项验证了
  1,701 个守卫名称及 10 条正常路径。前 839 条定向复扫为 827 条完整、
  9 条仅结构、3 条拒绝，原 827 份完整源码及两类位置表逐字节一致。
- 第 801 条已越过 PC 80，记录仍在方法 3968439 的 PC 153 拒绝。
  `options.alwaysArray.indexOf(options[key + 'Key'])` 位于条件分支，
  PC 114 和 PC 136 的捕获读取守卫需要与中间的属性读取按原序组合。
  `guarded-select-0-body.js` 在 API 12 O0/O2 复现该诊断，去掉条件只保留
  同一调用的对照可完整输出。证据位于 `ordered-800-839/801-tdz/`。

### 条件分支中的带守卫成员调用

- `xml2js` 现已完整输出。共用求值证明已验证方法 3968439 在 PC 153
  前的两次守卫读取、属性读取及参数顺序。原发布规则只允许把这种修复
  归到调用根，丢弃了以 PC 166 的比较为根的完整证据。现在由包含该调用
  的已验证表达式根发布，独立验证重新检查整棵操作数树。候选仍须修复
  一个实际未满足的成员引用。适用条件是原有运算数归属已把调用放入该根，
  且同一执行区间内的求值顺序及异常状态均可证明。
- API 12/24 的 O0/O2 共 432 次行为对照。覆盖比较结果作为三元表达式、
  `if` 条件及短路右侧，要求保留 getter、键转换、接收者、捕获提前读取
  和异常顺序。getter 会重新赋值捕获对象，后续参数应读取新对象，成员调用
  仍使用原接收者。旧二进制复现相同拒绝。扩展 CTest 通过 13 项，另有
  `phase_reference_test.cc:188`、`guarded_reference_arms_test.cc:249`
  两个断言在撤下修复的独立重建中同样失败。
- 前 839 条定向复扫为 828 条完整、9 条仅结构、2 条拒绝。原 827 份
  完整源码及两类位置表逐字节一致，清单仅第 801 条状态变化。Node 用
  同一 ABC 导出的 sax、选项及数组依赖执行了紧凑/展开结果、`alwaysArray`
  的元素和文本分支、数值转换、XML 往返及错误输入。证据见
  `801-tdz/complete839-comparison.json`、`xml2js-runtime.log`、
  `checked-root-tests.log` 和 `checked-root-baseline.log`。
- 按顺序下一条为第 809 条 `@protobufjs/inquire`（3971004），方法
  3971129 在树结构阶段拒绝。API 12 O0/O2 的普通 `eval(text)`、带 try
  及调用求值结果的样例复现同一错误。去掉 eval 后，带空 catch、短路和
  属性访问的对照完整输出。原始指令与样例位于 `ordered-800-839/809-inquire/`。

## 第 809 条的全局引用标识符（2026-11-22）

- 第 809 条 `@protobufjs/inquire`（3971004）的 3971129 在 PC 2 读取
  自由全局名称 `eval`，PC 56 通过值调用使用它。构树和发布重复使用绑定
  标识符检查，导致合法的严格模式读取被拒绝。两处改用按解码读写操作选择
  的公共检查，读取使用 ECMA-262 §13.1 的引用语法，赋值和声明仍使用
  严格绑定限制。普通读取、箭头读取、捕获后调用和异常区中的嵌套调用共享
  该规则。作用域校验仍核对实际遮蔽，值调用继续使用间接调用形式。
- 保留语法保留字、非法拼写和受遮蔽读取的拒绝。自由全局 `arguments`
  仍需证明目标函数及宿主包装器没有隐式参数绑定，原生 `arguments`
  读取走独立的调用帧证明。当前语法支持的名称范围仍为严格模式 ASCII。
  锁定 Ark 运行时的内建 `eval` 报不支持。Node 对照使用受控宿主函数，
  另用 Node 内建函数确认值调用不获得调用方作用域。
- Release 构建后 10 项定向 CTest 通过。API 12 的 36 份 O0/O2 字节码
  均完整输出，覆盖 14 份复现、箭头和捕获、普通读取、间接调用，以及
  `typeof`、原生参数和普通调用对照。Node 验证第 809 条和独立样例的
  252 次宿主调用对照、4 次间接调用及 2 次原生参数检查。
- 同一 ABC 前 839 条定向复扫为 829 条完整、9 条仅结构、1 条拒绝。
  原 828 条完整源码及两类位置表逐字节一致。唯一状态变化是第 809 条。
  证据见 `809-inquire/{complete839-comparison.json,runtime.log,ctest.log}`。
  下一条拒绝为第 824 条 `@taobao-ohos/pie`（3975156），当前诊断为
  `SyntaxResolutionError:1 > RestOwnershipError::kFrame`。全量验收保持暂停。

## 第 824 条的异步 rest 参数归属（2026-11-22）

- 第 824 条 `@taobao-ohos/pie` 的方法 3975512 在原始 PC 4 执行
  `COPYRESTARGS(1)`。参数帧本身有效。异步协议归一化保留 40 个工作
  指令位置，解码方法有 47 条指令，旧校验要求两个数组同长，无法验证
  原始 rest 参数槽是否被覆盖。公共归属证明改为收集原始指令对该物理槽
  的写入，按原始 PC 来源匹配工作图，再判断写入能否到达分配前缀。
  缺少工作映射的原始写入继续拒绝，因为工作图无法证明它在前缀之外。
  处理 I 条解码指令、P 个工作位置和 W 个该槽写入的上界为
  O(I + P log(W + 1))，索引占 O(W)。
- API 12 O0/O2 的异步函数、带 await 的函数、静态异步方法及工厂内异步
  方法共八份字节码复现旧拒绝，修复后和两份同步对照均完整输出。
  Node 验证 62 项空参数、尾部参数、对象身份、数组独立性、400 个参数、
  await 分支和拒绝。定向 11 项 CTest 通过，保留归一化丢失物理写入的
  反例和已有写入、逃逸、顺序反例。捕获 rest 样例在修复前的独立二进制
  已能输出，旧拒绝断言换成私有覆盖、捕获身份和数组独立性的运行检查。
- 前 839 条仍为 829 条完整、9 条仅结构、1 条拒绝。既有 829 条源码和
  两类位置表逐字节一致。第 824 条已越过 rest，下一处拒绝在方法 3975512
  的 `APPLY` 原始 PC 93。O0/O2 的异步存储函数调用和索引读取后调用
  可独立复现，真正的异步成员展开调用可输出。证据位于
  `824-pie/{trace.log,runtime.log,regression.log,complete839-comparison.json}`。

## 第 824 条的展开值调用接收者（2026-11-22）

- 方法 3975512 的 `APPLY` 在 PC 93 使用经寄存器传递的 `undefined`。
  普通图常将其折叠为立即值，分阶段图保留 PC 66 的无效果加载和独立暂存。
  调用规划原先只接受立即值，并把已保存的属性结果误认为成员引用。
  调度、调用规划和树操作数校验现共享同一接收者判定。复用立即值复制证明，
  接受直接立即值、已有重复字面量证明或独立暂存的无效果读取。临时值的
  生产仍由原语句负责。内联生产若要省略，需要先有对应的省略证明。
  依据锁定 ISA 的 APPLY 和 ECMA-262 EvaluateCall，真正成员引用仍须核对
  原始属性结果、接收者身份、读取次数、展开和异常次序。
- 固定 es2abc API 12 O0/O2 验证异步参数值调用、索引读取后调用和异步成员
  调用。原生反例保留 `null`、可抛错生产和未经证明的内联生产。真实记录在
  Node 的受控鸿蒙依赖替身中通过 13 项行为检查，覆盖单次 getter、单次展开、
  无接收者、参数身份、多参数及拒绝。未执行鸿蒙宿主模块。
- Release 和扩展定向 CTest 通过 8/10。剩下
  `phase_reference_test.cc:188`、`guarded_reference_arms_test.cc:249`
  在 43c4cf34 的独立重建中同样失败。同一基线已通过拆块展开的调用规划且
  仍拒绝独立的嵌套数组顺序样例，更新了这两处历史断言并保留变异验证。
- 前 839 条复扫为 830 条完整、9 条仅结构。原 829 条源码及两类位置表逐
  字节一致。第 840–879 条定向导出为 39 条完整、1 条拒绝。按顺序下一条为
  第 866 条 `Constants`（3990824），入口 3991000 在第二处类创建 PC 27
  拒绝。证据见 `824-pie/{apply-complete839-comparison.json,apply-verified-tests.log,
  apply-baseline-native.log,pie-runtime.log}`，以及 `ordered-840-879/baseline/`。

## 第 866 条的类初始化器外层绑定（2026-11-22）

- `Constants`（3990824）的旧回执只定位到入口 3991000 的第二处类创建
  PC 27。类失败转发复用已有输入阶段的证据提取，保留子方法位置和类型化
  原因。根因现场定位到初始化器 3991084 的 PC 154。PC 152 的外层词法读取
  经该位置传递后在 PC 156 检查 Hole。Closed 输入尚无外层绑定证明，把
  该值标为 `InternalValueReason::kMixed` 并拒绝。
- API 12 O0/O2 共 24 份独立探针。未导出的类或函数、可变外层绑定、
  静态字段、静态块及实例字段共 16 份复现同一类型化拒绝，其中两份是
  真实 TDZ。只使用字面量、通过模块槽读取已导出的类、同时需要类自身名
  和外层绑定的六份可输出。捕获工厂形参的两份更早停在类创建准备。
  Node 验证真实 TDZ 原样抛错，以及两个已支持的类初始化路径。
- 现有延迟族仅在有类自身绑定见证时接入外层捕获。普通静态和实例初始化器
  仍从封闭读取进入。共享捕获规划应按真实创建和调用位置收集需求并绑定
  外层槽。静态初始化以类初始化调用当时的状态为准，实例初始化须保留
  每次构造的词法读取。直到对应路径通过作用域、TDZ 和属性提交校验，
  第 866 条保持拒绝。三个定向 CTest 通过。证据位于
  `ordered-840-879/{866-diagnostic.json,866-oracle.log,866-diag-tests.log}`。
- 用最终版本复扫前 879 条，869 条完整、9 条仅结构、1 条拒绝。
  已有 869 份完整源码及两类位置表逐字节相同，唯一清单变化是第 866 条
  的诊断。完整对照见 `ordered-840-879/verified879-comparison.json`。

### 完整源码与共性验证

- 第 866 条 `Constants` 已输出完整源码。静态和实例初始化器共享带条件捕获
  的输入准备和捕获树构建。排定求值与发布源码时消费同一创建位置和外层槽绑定，
  并按各自的原生初始化位置保留读取、写入和异常顺序。适用条件是类创建位置、
  对应初始化器及原生放置已经证明，父作用域能提供可验证的词法绑定与 TDZ 见证。
- O0/O2 共 40 份探针，32 份完整，覆盖静态字段、静态块、实例字段、捕获形参
  和外层写入。Node 验证 `Constants` 的 36 个静态字段，以及独立探针的 12 项
  行为检查。真实 TDZ 用例作为反例验证保守拒绝。另有两处共性缺口。首次写入在
  类创建之后的绑定需要在父作用域规划时登记，用 `class Field { value = later; }
  let later = 13;` 验证合法的延迟读取。初始化器内创建闭包或内嵌类需要补齐子族
  的创建和绑定证明，已有 `static-capture-closure` 和 `static-capture-shadow`
  可重复验证。上述四类各有 O0/O2 探针仍拒绝。
- Release 构建和最终定向 CTest 通过 8/8。扩展验证的 `class_initializer_file_test`
  与 `static_fields_source_test` 均停在字段逻辑放置断言第 395 行。同一断言也在
  既有 `build/regression` 二进制复现。
- 前 999 条复扫为 988 条完整、9 条仅结构、2 条拒绝。原 987 份完整源码及两类
  位置表逐字节一致，清单只改变第 866 条状态。按顺序下一条为第 962 条
  `InternalRoute`（4031209），方法 4031781 的 PC 581 报迭代器关闭路径归属失败。
  证据见 `ordered-840-879/{verified999-capture-comparison.json,866-capture-matrix.json,
  866-runtime.log,866-final-after-census-tests.log,866-capture-final-tests.log,
  866-class-regression-baseline.log}`。

## 第 962 条的跨保护范围关闭尾部（2026-11-22）

- `InternalRoute`（4031209）的 `navigationJump`（4031781）在 PC 581 的
  多退出诊断触发完成端口重试。真正缺失的归属位于 PC 394 的关闭副本。
  循环保护体在 PC 661 结束，关闭副本的部分路径仍经过 PC 704、706、708 的
  寄存器搬运和跳转。旧条件只容纳紧贴保护范围末端的一条不可抛错指令。
- 关闭边界与循环体证明共用原始阶段的传输判定。仅普通单后继、不可抛错且
  没有语言效果的阶段可组成传输尾部。一次记忆化扫描确定仍须保护的阶段，
  接回非传输阶段或成环的路径仍须保护。适用条件是存在已识别且独立验证的
  循环包装器，关闭起点在保护体内，外部尾部与处理程序不重叠，并抵达原始
  退出端口。关闭入口、端口覆盖、私有值及其他作用域检查继续核对原始图。
  扫描对每个关闭至多一次，按原始阶段数使用线性时间和额外空间。
- 边界测试覆盖跨范围多次复制、可抛错调用反例、反向遍历和 200/201、400/800
  规模。关闭、循环体、迭代续接及源码对照 CTest 通过 16/16。另用当前二进制
  运行完成端口 ISA 源码对照通过，CTest 中该脚本默认调用的旧 `build/regression`
  在 `ordinary_siblings` 仍拒绝。12 份 O0/O2 独立编译探针覆盖值跨 `break`、
  外层 `continue`、`switch`、`catch` 和嵌套循环。六份已有完整输出及位置表
  逐字节一致。`continue-O2` 和真实记录都通过原关闭归属，进入同一个树操作数
  校验缺口。其余五份原拒绝的诊断一致。
- 前 999 条仍为 988 条完整、9 条仅结构、2 条拒绝。已有 988 份完整源码及
  两类位置表逐字节一致，仅第 962 条诊断推进。树验证当前把已由原生关闭拥有
  的 `ValueCopy` 当作需独立快照的值，现场是 PC 488，独立探针是 PC 206。
  构树已追溯这类搬运，边复制排程和验证尚无共同的来源解析。后续用实际边
  核对来源并在排程前解析，验证同边有写入时仍保留并行复制依赖。继续用
  `continue-O2` 端到端验证，保留独立 `catch`、多退出和嵌套的其他缺口。
- 证据位于 `ordered-920-999/{962-suffix-witness.log,962-wrapper-work.log,
  962-final-tests-fast.log,962-isa-current.log,962-probes/matrix-comparison.json,
  962-value-witness-stderr.log,verified999-wrapper-tail-comparison.json}`。

### 第 962 条的完整源码与复制验证

- `InternalRoute` 已输出完整源码。原生关闭的求值证明为仍需发布的 phi 输入
  保留其搬运来源。只有已证明由协议拥有、无可观察效果且维持值域的复制可被
  追溯。到达实际的 phi、原生迭代绑定或普通生产者即停止。来源索引按原始
  使用点保留，记忆化扫描消除重复追溯，时间和空间与使用点及复制链规模线性相关。
- 边复制在排程前取用已证明的输入，同时保留原始边和输入编号。校验从同一份
  已核验的来源重建期望值。原始图派生的两位置交换用例验证搬运消去后仍需一个
  循环临时量，并拒绝沿用未投影的排程。
- 定向 CTest 通过 20/20，完成端口 ISA 源码对照以当前构建单独运行通过。
  外层 `continue` 及其复制链变体的 O0/O2 源码通过 1,152 项 Node 差分，覆盖
  自然耗尽、关闭先于后续迭代、接收者、值身份和异常优先级。真实记录的源码
  通过 Node 语法检查及 14 项带鸿蒙依赖替身的路由行为测试。共 20 份独立编译
  探针有 9 份完整输出，新增两份 O2，原七份完整产物逐字节一致。合成交换通过
  排程层验证。独立 O0/O2 的循环交换、三值轮转、带用户 catch 和嵌套路径仍有
  各自的求值或控制缺口，继续保留对应拒绝。
- 前 999 条定向复扫为 989 条完整、9 条仅结构、1 条拒绝。原 988 条完整源码
  及两类位置表逐字节一致。按顺序下一条为第 988 条 `CSStockCardView`（4045966），
  方法 4047496 的逻辑选择归属校验拒绝，旧诊断位置为 PC 373。
- 证据位于 `ordered-920-999/{962-transport-final-tests.log,962-transport-isa-current.log,
  962-registered-test.log,962-transport-red.log,962-runtime.log,
  962-probes/transport-comparison.json,verified999-transport-comparison.json}`。

## 第 988 条的逻辑选择归属（2026-11-22）

- `CSStockCardView`（4045966）已输出完整源码。`checkAndSendCardEvent`
  （4047496）在 PC 187 的选择已经归入 PC 287 的成员调用求值序列，原先的
  局部选择登记仍保留。PC 373 来自后续选择的残留诊断上下文。
- 普通引用构建和联合选择引用构建统一按最终引用路径发布归属。只有路径已
  证明属于调用主体或由其拥有的前缀，才移除对应局部登记。独立前缀、原始
  读取、真假判断和保留边继续由既有证明约束。验证核对选择的确切调用，避免
  另一条已存在的调用路径为它提供覆盖。归属收集按原始操作和已发布路径的
  总长度线性扫描，不增加额外图重建。
- 24 份 O0/O2 独立探针均完整，新增十份。已有十四份源码与位置表逐字节一致。
  四类独立实编译用例通过 1,920 项 Node 差分，覆盖可选链、逻辑或、空值合并、
  嵌套调用和连续调用，核对 getter、键转换、异常先后、假值与接收者。真实
  记录通过语法检查及 13 项带鸿蒙依赖替身的调用检查。定向测试通过 7/7。
  扩展的 `logical_reference_routes_test` 仍在 200 字段字面量用例的第 93 行失败，已用
  改动前的 a603780e 单独重建，得到相同的排程数和操作诊断。
- 前 999 条为 990 条完整、9 条仅结构，原 989 份完整源码和两类位置表逐字节
  一致。扩展至前 1,079 条为 1,060 条完整、9 条仅结构、10 条拒绝。下一条为
  第 1,002 条 `StockDetailVM`（4064798），异步方法 `forceReRender`（4065639）
  的树操作数校验拒绝。
- 证据位于 `ordered-920-999/{988-owner-witness-stderr.log,988-owner-final-tests.log,
  988-routes-head-test.log,988-owner-node.log,988-runtime.log,988-probes/owner-comparison.json,
  verified1079-owner-final-comparison.json}`。

## 第 1,002 条的字面量字段值（2026-11-22）

- `StockDetailVM`（4064798）已输出完整源码。`forceReRender`（4065639）中，
  索引字段在经过等待结果的前置保存后写入空值合并的结果。流程校验识别了
  前置序列和末尾的实际值。操作数校验只在名称字段上做二次拆解，索引字段和
  展开字段交来完整序列时被当作不同值拒绝。
- 字面量流程校验现在使用现有的阶段值索引发布已检查的字段值。位置、动作顺序、
  保存目标和原始操作归属先由原证明核验。索引保留末尾的值对应，名称、索引、
  计算键和展开共用操作数入口。只在实际有前缀时写入索引，后续比对为常数工作。
- 22 份独立 O0/O2 编译探针有 15 份完整，12 份新增。原三份源码和两类位置表
  逐字节一致。480 项 Node 差分覆盖多个等待、数组索引、对象展开、真假值保留、
  接收者、getter、拒绝顺序和本地 `catch`。动态键、嵌套对象和条件分支内挂起的
  既有字面量规划或调用引用缺口仍有代表用例。真实记录通过语法检查和 10 项
  带鸿蒙依赖替身的验证，覆盖高度计算、短路拒绝和后续卡片生成顺序。
- 定向 CTest 12/13。`literal_field_forests_source_test` 的 TDZ 反例继续拒绝。
  该测试的原因链断言在改动前和改动后均失败，实际原因链一致。
- 前 1,079 条为 1,061 条完整、9 条仅结构、9 条拒绝。原 1,060 份完整源码及
  两类位置表逐字节一致。按顺序下一条为第 1,012 条 `TraceMonitorConstants`
  （4072815），入口 4073074 的 PC 62 报类初始化流程失败。
- 证据见 `ordered-920-999/{1002-prefix-witness-stderr.log,1002-field-values-tests.log,
  1002-literal-forests-baseline.log,1002-field-values-red.log,1002-runtime.log,
  1002-probes/field-values-comparison.json,verified1079-field-values-comparison.json}`。

## 第 1,012 条的同一创建者内多类初始化（2026-11-22）

- `TraceMonitorConstants`（4072815）已输出完整源码。模块入口 4073074 的三组
  类创建、自绑定写入和静态初始化调用分别位于 PC 62/73/88、110/121/136
  和 158/169/184。三组私有写入均通过候选检查。旧读取在第一份整族证明
  成功后提前结束，只发布第一组顺序证明，后面的 PC 121 写入被类投影判作
  初始化前逃逸。外层诊断位置为首次类创建 PC 62。
- 普通和异常相位创建者共用一次候选表汇总。闭合体检查与整族证明都按原始
  创建操作归属，每个调用消费其自己的词法槽、类值和安装顺序。完成全部候选
  后才发布创建者顺序。下游按创建操作取对应成员和初始化树，继续使用原有
  外层捕获绑定和异常验证。
- 两组独立编译的三兄弟类用例覆盖纯整族证明、闭合体与整族证明混用、
  自绑定身份和读取先前完成的类。O0/O2 共 16 项 Node 场景验证初始化顺序、
  各组抛出时的异常身份及未执行的后续初始化。原二进制复现拒绝。真实记录
  通过 `node --check` 和 21 项带依赖替身的行为检查，覆盖两个 ID 表、配置
  缓存和失败回退、热补丁入口及第二个类初始化抛出。
- 闭包函数内的同类组合已越过顺序拒绝。捕获外层参数的静态初始化仍到达
  `kCaptureEnclosure`，只调用全局函数的变体到达 `TreeSemanticError::kOperand`。
  两者各有独立 O0/O2 探针供后续阶段验证。24 类独立模块探针完整。48 和
  96 类触及内部值语义拒绝，200/201/400 类触及内存上限。单类范围证明仍会
  重建创建者级效果和作用域事实，需要共享索引及按使用链读取才能验证大规模
  多类组合。现有资源限制继续生效。
- 定向 CTest 30/33。三项失败用改动前二进制复现。`closed_class_fields_test`
  在 Release 下段错误，`class_initializer_file_test` 在第 395 行断言失败，
  `class_initializer_composition_source_test` 的计算键反例原因链断言失败。
- 前 1,079 条为 1,062 条完整、9 条仅结构、8 条拒绝。旧 1,061 份完整源码、
  入口位置和方法位置逐字节一致。下一条为第 1,038 条 `ImageUtil`（4087144），
  异步方法 `arrayBufferToLocalPath`（4087600）的原始 PC 978、工作 PC 897
  报成员调用引用跨区快照。
- 证据见 `ordered-920-999/{1012-debug-observer.log,1012-runtime.log,
  1012-sibling-before.log,1012-ctest-final.log,1012-baseline-unit.log,
  1012-composition-baseline.log,1012-probes/,1012-scale/,
  verified1079-class-census-comparison.json}`。

## 第 1,038 条的异常快照等价（2026-11-22）

- `ImageUtil`（4087144）已输出完整源码。异步方法 `arrayBufferToLocalPath`
  （4087600）在 PC 895 读取日志成员，PC 978 使用原接收者调用。
  参数内 PC 924 和 PC 944 的加法均到达 PC 1037 的外层异常处理器。
  PC 861–867 和 PC 929–935 的四组传送读取相同的四个 `phi` 值。
  旧快照使用两组独立的复制结果比较异常状态，因而拒绝整个成员调用。
  结果提交保存路线也保留该拒绝，因为这四个槽的其他异常需求还包含
  无生产操作的 `phi` 值。
- 复用公共 SSA 值身份及全异常流支配证明。对于真实 catch 槽需要的纯复制，
  只在首次保存的成功提交支配后续读取时复用。重新进入源 `phi` 或 catch
  定义后抵达后续读取，也必经首次保存，因此不会混用不同激活的快照。
  有序候选索引按源值和支配区间复用定义，避免逐复制遍历控制图。
- 已通过的原有引用调度直接返回。原调度缺少成员引用且存在可复用快照时，
  才使用已证明的候选重新规划。验证独立重证候选并复用已算出的支配树。
  原始 getter、接收者、参数顺序、异常处理器和异常状态覆盖仍由公共验证确认。
- 原生探针覆盖三个 ISA profile、寄存器传送与拆块、200/201/400 规模。
  将较早保存错误替换为较晚保存，或把真实不同的异常槽值强制合并，均被拒绝。
  新增专项测试在修改前失败，修改后通过。独立编译的 O0/O2 同值和嵌套 catch
  探针保持既有输出，真实变值探针保持拒绝及原有原因。
- 真记录在 Node 的鸿蒙依赖替身下通过 7 条运行路径，涵盖缓存命中、写入、
  打开和写入拒绝、日志成员接收者、日志参数抛出及各资源的清理顺序。
  定向 CTest 8/8 通过。旧 `phase_reference_test` 在同一断言处失败，
  修改前独立重建可复现。
- 前 1,079 条定向复扫为 1,063 条完整、9 条仅结构、7 条拒绝。旧 1,062
  份完整源码及两类位置表逐字节一致。下一条为第 1,044 条 `MarsDataJson`
  （4090388），方法 4090688 的 PC 239 报迭代器关闭路径的完成载荷未获证明。
- 证据见 `ordered-920-999/{1038-copy-root.log,1038-stage-mismatch.log,
  1038-native-baseline.log,1038-targeted-tests.log,1038-independent-final.log,
  1038-runtime.log,verified1079-snapshot-alias-final-comparison.json}`。

## 第 1,044 条的迭代器关闭入口载荷（2026-11-22）

- `MarsDataJson`（4090388）的匿名方法 4090688 有两条提前返回边共用迭代器
  关闭代码。PC 214 与 PC 219 的提交边进入 PC 221，返回载荷在这里由 SSA
  `phi` 合并。旧入口推导把合并值用于它尚未定义的入边，公共完成关系在检查
  入边可用性时拒绝了该证据。
- 关闭入口推导通过现有 SSA 输入按边取得载荷，只对入口定义的 `phi` 做映射。
  可用性、进入 `phi` 后的载荷和退出值由原公共完成关系验证。映射按已排序输入
  查找，不依赖 `phi` 的入边数量、源语言写法或寄存器分配。
- 独立 O0/O2 样例覆盖 `??`、条件表达式、带可选链的求值以及外层 `catch`。
  Node 对比包含 getter 求值顺序、返回对象身份、迭代器接收者和异常优先级。
  定向 CTest 10/10 通过，迭代器关闭集成测试执行 3,456 项对比。旧引擎在
  `returnNullish/O2` 因同一载荷证据拒绝。嵌套迭代器的独立完成口缺口仍保留。
- 前 1,079 条复扫仍为 1,063 条完整、9 条仅结构、7 条拒绝。已完整的
  1,063 份源码及两类位置表均逐字节一致。第 1,044 条已通过关闭载荷证明，
  现阻塞于 `convertTextNodeToSprite`（4091127）PC 980 的 `kLiteralStagedStorage`。
  此问题可由 `try` 内的嵌套对象与数组独立在 O0/O2 复现。移出 `try` 后
  同一构造完整恢复。第 1,044 条的源码验收仍待此项修复。
- 证据见 `ordered-920-999/{1044-entry-baseline-test.log,1044-entry-tests.log,
  1044-entry-after,1044-nested-literal-probes,verified1079-close-entry-comparison.json}`。

## 分阶段字面量消费已证明的原生子构造（2026-11-22）

- 独立 O0/O2 临界样例的父对象经过条件字段后，直接消费已通过普通
  `LiteralPlan` 的数组或对象。旧分阶段计划只索引暂存的子构造，误把原生
  子构造当成分配之后的外部叶子，拒绝整个有序构造。
- 由现有分阶段构造分析统一验证两种子构造的唯一实际读取、原始效果顺序、
  SSA 可用性、异常分发和抛出前快照。独立原生子构造保留原字面量证据，
  在共享效果链上消费其投影范围，在树中保留原先的表达式构造。一个子构造
  若不能满足这些条件，父构造仍需原方式验证。额外扫描与索引分别为
  O(操作数 + 初始化写入数) 和 O(操作数)。
- 新增实编译测试覆盖直接数组、直接对象、混合嵌套和成员调用包装。
  O0/O2 共 144 项 Node 对比检查执行顺序、成员接收者、原对象与异常身份、
  自有属性描述符和继承 setter。旧引擎在 `array/O0` 复现暂存存储拒绝。
  定向 CTest 通过 15/16，`literal_field_forests_source_test` 的 TDZ
  诊断断言在逐文件恢复并重建的旧引擎也失败。
- 前 1,079 条定向复扫为 1,063 条完整、9 条仅结构、7 条拒绝。每条
  记录的清单条目一致，原 1,063 份完整源码及两类位置表逐字节一致。
- 真实第 1,044 条仍报 PC 980 的 `kLiteralStagedStorage`。其内层 PC 984
  对象的 PC 1165 字段使用成员调用结果。PC 1083 的 `ldlexvar` 及 PC 1087
  的 Hole guard 在该字段计划之外保留为晚到读取，PC 1093 取属性和 PC 1161
  调用共用读取结果。下一步按同一字段求值证明核对受检查绑定读取的有效
  消费、异常和执行归属。真实 TDZ 的两个闭包探针仍在树流程验证拒绝，
  已初始化的闭包探针在 O0/O2 可完整恢复。
- 证据见 `ordered-920-999/{1044-mixed-before,1044-mixed-ctest.log,
  1044-mixed-diag.log,1044-nested-literal-probes,
  verified1079-mixed-literal-final-comparison.json}`。

## 分阶段字段内受检查的词法读取（2026-11-22）

- 第 1,044 条的 PC 1083 读取和 PC 1087 guard 已由 `GuardedRead` 证明。
  PC 1093 的属性查找及 PC 1161 成员调用已共用原接收者，调用也已归属
  PC 1165 字段。在旧计划里，修复受检查读取仅从待修复的调用引用开始。
  已正确配对的成员引用因此仍把读取留作字段外的晚到值。
- 字段 RHS 和调用共享现有的受检查操作数证明。唯一原始使用、guard 成功边、
  求值顺序、异常派发和抛出前快照仍各自核验。原生实参仅复用已独立通过的
  字面量顺序证明。字段内层证明与外层构造重叠时，校验共同的已证明字面量
  归属。成功接入字段后，原构造计划重证暂存定义和数组的发布边界。
- 独立 DevEco 实编译覆盖带外层调用的字段、直接返回的数组，以及调用前后
  两种捕获初始化状态，涵盖 API 12/24 的 O0/O2。新增场景的 288 项 Node
  对比核对真实 TDZ、接收者、getter 和参数的顺序、异常身份。混合字面量
  测试合计 432 项。旧引擎在 `checkedArgument/API12/O0` 同样报暂存存储
  缺口。定向 CTest 15/16，既有 TDZ 诊断断言在旧引擎逐项相同。
- 前 1,079 条有 1,063 条完整、9 条仅结构、7 条拒绝，原完整源码及两类
  位置表逐字节一致。清单只改变第 1,044 条的首个阻塞。原 PC 980 暂存数组
  证明通过，现拒绝 PC 909 的外层成员调用。操作数顺序能匹配该调用，但
  刷新后无法重新证明 PC 726 和 PC 759 字段的既有选值归属，因此回退调用
  发布。该记录的完整源码和运行验收仍待恢复。
- 证据见 `ordered-920-999/{1044-checked-before,1044-checked-new-test.log,
  1044-checked-ctest.log,1044-tdz-handoff.log,1044-tdz-refresh.log,
  verified1079-checked-field-comparison.json}`。

## 第 1,044 条的完整源码和字段归属验收（2026-11-22）

- PC 909 的成员调用已能通过顺序和异常区间检查，但发布后引用从待修复
  变为已内联，旧发现入口随之丢掉 PC 726、759 两个字段的原始可用值入边。
  实参归属索引现在复用已证明的字面量实参边界。验证从原始活使用重建唯一
  读取，同一调用的其他实参和有额外读取的字面量无法继承该归属。
- 同一记录的 `handleRichText` 随后暴露 PC 850 的已初始化词法检查。
  字段效果分析通过公共初始化证明把该检查归入原读取，保留其原始位置。
  真实 TDZ 仍走受检查读证明并保留异常派发、求值顺序和快照。
- API 12/24 的 O0/O2 实编译覆盖保留值的多个字段、直接数组和成员调用、
  已初始化捕获及真实 TDZ。混合字面量测试通过 672 项 Node 对比，本轮新增
  240 项。回退引擎复现字段归属及已初始化字段的调用拒绝。原生索引测试
  检查错误实参和额外使用的反例，并继续验证 200/201/400/800 级线性规模。
- `MarsDataJson`（4090388）完整产出 453 行 ETS。实际生成方法在 Node
  中替换鸿蒙依赖后通过 9 条场景，覆盖字段默认值及 getter 次序、颜色转换、
  提前返回的迭代器关闭、关闭异常和原异常身份。两类位置表随源码发布。
- 前 1,079 条复扫为 1,064 条完整、9 条仅结构、6 条拒绝。唯一状态变化
  是此条。旧 1,063 份完整源码及两类位置表逐字节一致。定向 CTest 13/16
  通过。旧引擎复现 `literal_field_forests_source_test` 的 TDZ 断言和
  `initialized_guard_test` 第 25 行的失败，后者导致其依赖测试未运行。
  带两个独立原生数组参数和保留字段的额外 O2 探针仍在调用引用处拒绝。
- 按顺序下一条为第 1,055 条 `AnimationPlayerContext`（4097057），
  `determineContextType`（4098359）报 `ArrayInitializationError::kOperand`。
  证据见 `ordered-920-999/{1044-selection-node.log,1044-selection-ctest.log,
  1044-runtime.log,1044-selections-before,1055-insns.jsonl,
  verified1079-stable-literal-reference-comparison.json}`。

## 第 1,055 条的数组挂起与晚到常量（2026-11-22）

- `determineContextType`（4098359）的展开操作消费 `await` 的结果。数组
  操作数规划原先拒绝挂起值。现在复用分阶段求值图，同一套数组构造证明
  检查原始恢复边、异常派发、执行次序和唯一归属。普通元素和展开元素均可
  消费已通过这些检查的挂起值，构树校验仍验证挂起表达式及其异常边。
- 放行挂起后，运行对比发现数组尾项 `0` 被生成成 `undefined`。值在字节码
  与值图中保留，但数组规划把在分配之后才出现的立即数复制当作已可用的
  快照。现在用共享的 `ImmediateCopyOperand` 证明这些值可以重物化，复用
  字面量计划的立即数证据。验证从原始值图重新证明该标记。其他晚到值仍须
  满足值可用性与求值顺序检查。
- API 12/24 实编译样例通过 492 条 Node 行为对比。异步 O0/O2 覆盖普通
  元素、展开、调用实参里的两次挂起、异常捕获以及晚到常量。生成器 O0 验证
  `next`、`throw`、`return` 恢复。用例检查接收者、迭代次序、拒绝和异常
  身份。生成器 O2 探针仍在既有 `FunctionEmitError` 处被拒绝，修复前后回执
  一致。含独立内层数组与额外展开的探针还需要证明内层数组结果的独立归属，
  原探针在 `kSharedOperand` 处停止。
- 前 1,079 条复扫仍为 1,064 条完整、9 条仅结构、6 条拒绝。已有完整源码
  及两类位置表逐字节一致。第 1,055 条的首个失败由数组操作数转到模块入口
  `func_main_0`（4097674）下的类初始化器。入口本身的分阶段求值计划已通过。
  类初始化器 4098332 在 PC 144、165 创建两个函数，旧的类字段构树路径提交
  空的子函数绑定，求值计划因此报 `kOwnership`。静态和实例字段共用此路径。
  代表性验证场景是字段持有闭包，以及字段初始化期间调用捕获外部变量的闭包。
  定向 CTest 9/10 通过，唯一失败为 `literal_call_source_test` 第 1139 行，
  同一断言也见于修复前的定向日志。
- 证据见 `ordered-920-999/{1055-await-before,1055-await-node.log,
  1055-await-ctest.log,1055-probes,1055-module-projection.log,
  1055-module-return.log,1055-method-4098332-insns.jsonl,
  verified1079-array-suspension-comparison.json}`。

## 第 1,055 条的类初始化器函数族（2026-11-22）

- 静态和实例初始化器共用字段体表示。含函数创建的初始化器按真实
  `DEFINEMETHOD` 入口准备函数族，复用已有的子函数绑定、捕获传递、写入
  证明、命名和原始位置映射。类的构造器和字段专用投影继续验证初始化语义。
  打印结果保留子函数的位置数据。无子函数的字段继续使用单棵树，已有类自身
  绑定证书仍负责相关的静态初始化顺序。
- 创建索引增加按创建者的查询，字段准备无需重读函数体来查找后代。实例
  初始化器按所属类操作及方法排序，构造器、捕获及字段准备均只查询该类
  的区间。两类索引均在原有证明的资源预算内构建和查询。
- API 12/24、O0/O2 通过 36 条 Node 比较。覆盖静态和实例字段、普通函数
  和箭头、立即调用并返回捕获其局部变量的闭包、跨实例共享的可写捕获、
  字段顺序和异常身份。字段箭头捕获实例 `this` 已通过函数族建树，仍需证明
  编译器所用的临时绑定如何投影为 JS 的词法接收者。直接把它改写为普通
  函数会改变接收者，因此该样例仍在字段打印阶段拒绝。
- `AnimationPlayerContext`（4097057）生成 841 行完整 ETS。导出的两个
  位置文件仍为显式空数组，未验收该记录的源映射。
  Mock 鸿蒙依赖后，Node 验证模块初始化顺序、两个延迟回调及八条上下文
  判定路径。前 1,079 条复扫为 1,065 条完整、9 条仅结构、5 条拒绝；已有
  1,064 份完整源码和双位置表逐字节一致。唯一状态变化为第 1,055 条。
- 四项源码测试和三项单元检查通过。其余四项观察到修复前已有的失败。
  `class_initializer_composition_source_test`
  的 `computed` 用例期望的诊断与实际不同。`descendant_classes_cli_test`
  的 setter 用例产生多余的 `)`。更早的基线也记录了 `closed_class_fields_test`
  的段错误与 `class_initializer_file_test` 第 395 行的断言。按记录顺序接下来是第 1,061 条
  `MarsNativePlayerContext`（4104603），方法 4104916 原始 PC 3807 的 await
  区间证明失败。证据见 `ordered-920-999/{1055-field-closures,
  verified1079-class-field-closures-comparison.json}`。

## 第 1,061 条的 await 寄存器复制证明（2026-11-22）

- `MarsNativePlayerContext.init`（4104916）的原始 PC 3807 开始 `await`。
  前置的 `lda v11` 改写累加器，旧的相邻 `mov` 回扫因此漏掉仍然有效的
  帧寄存器相等关系。反方向也有风险，若相邻的第二个复制覆写源寄存器，
  旧列表仍可能保留第一个复制曾成立的关系。
- 现在从已解码指令抽取复制与写入，按普通、恢复和异常边计算寄存器等价
  类。多条可以到达的入边取等价关系的交集。异常只从指令 Before 传入，
  catch 重新定义累加器。只归一化在所有入边上已证明两端相等的纯复制，
  原有 await 布局、私有状态、拒绝分派和原始 PC 验证继续独立检查。
  槽位只跟踪复制涉及的寄存器，数据流存储为 O(B×R+I)，B 为基本块数、
  R 为跟踪槽位数、I 为指令数。按已有字节预算准入，遍历沿用函数时间检查。
- 定向 8 项 CTest 通过。新增断言覆盖累加器加载、复制穿过挂起恢复、分支
  信息取交集、覆写源寄存器、catch 前的帧状态及异常累加器，以及 200、201、
  400、800 次复制。既有 `async_for_of_await` 默认优化和 O0 各通过 864 次
  Node 差分。CSService 第 1,074 条仍报 await 区间诊断，需在轮到该记录时
  证明它缺失的是哪条条件。当前复制证明只覆盖已证实相等的纯复制。
- 第 1,061 条生成 636 行完整 ETS。替换鸿蒙依赖后，真实 `init` 通过八条
  Node 场景，覆盖独立图片等待、并行等待二进制资源、错误身份、状态和回调
  次序。该记录的两个源位置文件仍为空。一次选定函数性能采样记录读取约
  28.3ms，求值和构树所在的处理段约 88.8ms。
- 前 1,079 条为 1,066 条完整、9 条仅结构、4 条拒绝。唯一状态变化为第
  1,061 条，已有 1,065 份源码及两类位置文件逐字节一致。下一条是第 1,062
  条 `AnimationPlayground`（4105625），方法 4109396 原始 PC 449 的调用引用
  归属。证据见 `ordered-920-999/{1061-await,verified1079-await-copy-proof-comparison.json}`。

## 第 1,062 条的嵌套参数与调用执行根（2026-11-22）

- `AnimationPlayground.handleLoadScene`（4109396）的原始 PC 316 读取成员，
  PC 322 和 361 分别开始外层与内层对象，PC 449 调用后在 PC 453 执行
  `await`。对象证明和成员引用修复已经找到完整的事件区间，求值过程却只
  检查当前执行根本身是否是待修复的调用。调用已归属于 `await`，因此原有
  发布逻辑丢掉了这条已证实的修复。
- 现用相同的调用引用证据，沿已通过操作数、事件次序和异常状态验证的
  执行边把修复结果传到原执行根。验证从发布的根独立走同一组已拥有操作数。
  新修复不会把原本独立执行的调用移到别处，字段、条件臂和 getter 仍需
  满足各自的原有证明。
- API 12/24 的 O0/O2 通过 480 条独立 Node 对照。覆盖含条件臂的嵌套对象、
  两个兄弟嵌套对象、前置保留值和捕获回调、直接参数对照、getter 重绑定、
  调用接收者和 Promise 拒绝。定向 11 项 CTest 通过。真实记录生成 1,416 行
  ETS。替换鸿蒙依赖后，真实 `handleLoadScene` 通过九条场景，验证 URL、
  参数次序、回调、保留异常与转换异常的行为。两个位置文件仍为空。
- 前 1,079 条复扫为 1,067 条完整、9 条仅结构、3 条拒绝。第 1,062 条是
  本次复扫唯一变化，已有 1,066 份源码及两类位置文件逐字节一致。按原序
  下一条为第 1,064 条 `AnimationTestCases`（4113558），方法 4117927 的
  `DerivedProjectionError`。锁定 ISA 的指令视图在原始 PC 43 看到显式范围
  `super`，定向跟踪确认范围投影报 `DerivedConstructorError::kGuard`。
  证据见 `ordered-920-999/{1062-reference,1064-derived,
  verified1079-saved-reference-root-comparison.json}`。

## AnimationTestCases 的异步闭包接收者（2026-11-22）

- 第 1,064 条构造器 4117927 在 PC 43 完成显式范围 `super`，首次失效于 PC 1655
  的已初始化检查。PC 625 起创建的 42 个异步回调没有获得捕获保留证据。
  原始控制流分析拒绝未重建的挂起指令，其中 6 个回调另有本地环境分配和写入。
  问题也可由返回闭包或在 handler 内使用捕获的异步函数触发。
- 捕获分析复用异常边选择、SSA 和环境绑定，按锁定 ISA 只观察原始协程指令
  的寄存器与恢复边。恢复使用保存帧，写入仍按实际环境实例绑定，外层写入及
  未知后代保持保守。源码协程图仍由原有归一化验证。父级已初始化接收者事实
  通过同一个捕获重绑定传到普通和分阶段子函数，并按原操作复核守卫归属。
- O0/O2 独立编译覆盖直接异步读取、嵌套转发、私有环境与返回闭包、异常捕获，
  共 48 条 Node 行为对照。反例覆盖恢复后、handler 和更深后代写入外层单元。
  13 项定向 CTest 中 8 项通过，另外 5 项在重建的起点 `0d17103b` 上复现
  相同断言。前 1,079 条定向复扫保持 1,067 完整、9 仅结构、3 拒绝，已有
  1,067 份源码及两类位置文件逐字节一致。
- 第 1,064 条是复扫唯一变更的拒绝。现在到达子方法 4114894 的原始 PC 180。
  成员引用 Op 43 已识别，参数的两个字面量仍是分段构建，外层分配 Op 45
  没有原执行区间，引用组合因无法越过字段结束事件 Op 62 保留拒绝。
  证据见 `ordered-920-999/{1064-derived,verified1079-async-receiver-comparison.json}`。
  后续继续该记录，统一核对字面量参数的读取、外层持有的 getter 引用及异常快照。

### 字面量参数的已证明接收者检查

- 原始 PC 139、164 的已初始化接收者检查已由 family 证明消除，分段对象仍
  把它们计为独立效果，分别隔开内外字面量的字段区间。对象归属现在在共同
  效果顺序索引中消费已证明的守卫，在使用及异常记录中也采用该投影。实际词法
  加载、getter、字段提交、调用、异常边和前置可达性仍由原有分析验证。
- SDK 的 O0/O2 直接参数、嵌套参数、兄弟参数及异常处理样例通过 60 次 Node
  对照，覆盖 getter 重绑定、接收者、字段抛错、拒绝和异常身份。起点
  `bdec2453` 在相同样例拒绝。新增回归和已有定向 CTest 共 11 项通过。
  第 12 项 `literal_field_forests_source_test` 的 TDZ 仍拒绝，诊断断言
  在重建的起点也以同样方式失败。
- 第 1,064 条生成完整的 1,582 行 ETS，两个位置文件的坐标列表为空。
  替换鸿蒙依赖后执行真实构造器和回调，通过 11 个场景，包括 `super` 的
  参数和抛错、字段读取顺序、保留调用引用、Promise 拒绝、QuickFix 和事件回调。
- 前 1,079 条定向复扫为 1,068 完整、9 仅结构、2 拒绝。第 1,064 条是
  唯一状态变化，已有 1,067 份源码与两类位置文件逐字节一致。证据见
  `ordered-920-999/{1064-derived,verified1079-receiver-effect-order-comparison.json}`。
  下一条是第 1,074 条 `CSService`（4121707），方法 4122529 在原始 PC 629
  拒绝 await 区间。该协议的正常恢复分支从 PC 688 跳回 PC 331，待核对
  去除寄存器复制之后的恢复边和异常边。

## CSService 的 await 循环恢复边（2026-11-22）

- 第 1,074 条方法 4122529 的原始 PC 629 在目录遍历中等待异步操作。已有
  复制证明消除协议间的冗余搬运，并把原始 PC 688 的正常恢复边重定位到
  PC 333 对应的指令。拒绝原因是区间识别只接受物理位置更晚的外部目标。
- 向前、向后、相邻目标走同一个验证。重定位保留正常与拒绝边各自的目标，
  原始异常派发、再次进入协议和 catch 可见寄存器检查继续执行。回边和
  折叠前的比较结果是否可移除是两个条件。新增后向 CFG 索引证明累加器
  在任意读取前已经覆盖，保留透明块、保存帧恢复和真实读取的区别。
  一份索引服务所有恢复点，模式常量分析复用同一正常 CFG，重定位按分支
  顺序消费候选。现有临时跳转编码宽度仍受 ISA 和重定位能力约束。
- 解码测试覆盖向后目标、区间内部目标、经透明跳转读取旧累加器的反例以及
  200/201/400/800 个跳转块。SDK O0/O2 的循环与异常处理通过 56 次 Node
  对照，旧引擎在 O2 拒绝。已有 async for-of 的默认优化和 O0 分别通过
  864 次对照，定向 CTest 9/9 通过。日志位于 `ordered-920-999/1074-await`。
- 第 1,074 条生成 636 行 ETS，两个位置文件的坐标列表为空。用内存文件
  系统执行真实 `deleteDirectory`，递归顺序、迭代器关闭、同步和异步异常
  身份及 QuickFix 共 11 个场景通过。前 1,079 条复扫为 1,069 完整、9 仅结构、
  1 拒绝。第 1,074 条是唯一变化，已有 1,068 份源码与两类位置文件逐字节一致。
  对照见 `ordered-920-999/verified1079-await-backedge-comparison.json`。
- 下一条是第 1,076 条 `CSTemplateComponent`（4123477），方法 4125167
  的派生构造器投影报 `DerivedProjectionError::kProtocol`。PC 43 是显式
  范围 `super`，PC 56 把结果保存至词法槽 1。PC 538 创建的 4123903 号
  闭包在自身 PC 99 写入捕获槽 0，当前全有全无的捕获保留证明随即丢失，
  构造器在 PC 552 拒绝接收者检查。后续须沿实际捕获边核对每个写入所绑定的
  环境实例与槽位。可用同实例不同槽、同槽不同实例、后代确实写入目标槽
  以及未知写入进行验证。定向解码和诊断见 `ordered-920-999/1076-derived`。

## 第 1,076 条的闭包写入与接收者证明（2026-11-22）

- 原始 PC 538 创建的闭包通过子方法写入构造器环境的槽 0。以整条环境
  为粒度的否定结果把槽 1 一并标记为可写，导致 PC 552 的接收者检查
  无法使用 PC 56 的 `super` 结果。每个可达方法体现在只解析一次，
  沿实际创建边合成相对入口环境的写入地址。两条创建边形成相同依赖时
  合并传播，写入子调用自身新环境的槽不计入其对父调用的写入。
- 普通和异常控制流共用创建点到环境实例及槽位的解析。未知写入沿用保守
  处理，实际写入接收者槽位仍阻止发布不可变接收者证明。普通路径用可达
  DAG 和按槽写入并集界定读取，可能保守合并不相交的路径。异常路径的
  初始化检查继续保留原有支配和 Commit 要求。仅跟踪环境级可见性的通用
  初始化计划仍将已知写入视为可见性边界。它还需要按激活及读取点分别
  证明初始化；代表复现是在带异常边的构造器中，读取一个会被闭包写入的
  无关槽，同时验证另一个槽的接收者。
- 原生守卫验证覆盖同环境不同槽、透传后代、确实写入接收者和环境逃逸。
  SDK O0/O2 通过 96 条异步行为对照，包括异常处理中的写入、读写后代和
  子环境中的私有写入。原有成员引用另有 60 条对照通过。定向 CTest
  11/11 通过。前 1,079 条复扫仍是 1,069 完整、9 仅结构、1 拒绝。
  1,069 份已有源码和两类位置文件逐字节一致。证据见
  `ordered-920-999/verified1079-capture-writes-comparison.json`。
- 第 1,076 条已越过派生构造器投影。现在最先拒绝的是方法 4123763，
  PC 534 的成员调用。PC 398 读取的成员在参数分支前保存，参数中的可选
  访问跨分支合并。SDK O0/O2 的独立原型在普通流可恢复，`try` 变体
  均复现保留引用拒绝。继续检查现有跨区域表达式组合对异常状态和
  操作数汇合的共同证明。原型和指令证据见 `ordered-920-999/1076-derived`。

## 第 1,076 条的成员引用与选择汇合（2026-11-22）

- 两个独立的共性问题阻塞同类调用。分阶段表达式组合要求恰好两条边
  到达汇合，无法消费多个可选臂共享的已证明选择。现在复用完整的
  原始 phi 归属，在已有的区域异常检查中统计实际汇合边。所有汇合入口
  必须来自该区域，各原始抛错点仍须具有一致的派发和快照。检测额外外部
  入口的工作只增加每条已访问边上的常数操作。
- 真实方法还有独立的前缀所有权缺口。PC 465 已证明的接收者检查被当作
  额外源码读取，阻碍 PC 461 的载入和 PC 470 的属性读取形成同一选择
  前缀。前缀用途和效果索引现共用已有接收者守卫证明，保留原始位置、
  成功值和未消除的其他检查。PC 398 的成员获取早于参数，PC 534 仍以
  原接收者调用。相同诊断也可能来自两个顺序选择中第一个未取得前缀
  所有权，当前有独立原型，后续须证明其执行区间和跨选择引用依赖。
- SDK O0/O2 的成员引用矩阵通过 4,200 次 Node 对照，覆盖多个可选臂、
  拼接前后参数、调用内外的 `try`、getter 重绑定、异常身份及原接收者。
  已捕获接收者的异步变体使旧引擎在 O0 拒绝，修复后 O0/O2 均通过。
  定向 CTest 20/20 通过，包含原有外部事件、不同异常作用域和被篡改
  证明的反例。
- 第 1,076 条生成 676 行完整 ETS。用外部依赖替身执行真实构造器和
  折叠状态回调，验证 `super` 参数与异常、名单和解析失败、成员获取
  顺序、getter 重绑定、原异常、二次读取、接收者和 QuickFix，共 10 个
  场景。两个位置文件的坐标列表为空。证据见
  `ordered-920-999/{1076-derived,verified1079-selection-guard-comparison.json}`。
- 前 1,079 条复扫是 1,070 完整、9 仅结构。第 1,076 条是唯一状态变化，
  1,069 份既有源码与两类位置文件逐字节一致。按同一哈希和原始顺序
  扩扫第 1,080 到 1,159 条，得 76 完整、4 拒绝。下一条拒绝是第
  1,086 条 `CSWalletAcJSApiHandler`（4129806），方法 4130544 在
  PC 1727 报词法环境更新证明错误。全量验收仍保持暂停。

## 第 1,086 条的活动环境与内层首次分配（2026-11-22）

- `CSWalletAcJSApiHandler` 方法 4130544 的外层回边回到 PC 726。
  PC 1373 首次分配内层环境。PC 1462 的换代从 PC 1461 退出的活动
  环境接收原槽值，并回到 PC 1379 的公共头。旧证明将 PC 726 仅供
  换代探测读取的残留 SSA 值与活动代际一起合并，错误要求 PC 1373
  存在支配它的退出。PC 1727 的早期诊断来自 PC 1710 的分配失败边，
  该边继续按源码契约已有的资源失败处理。
- 环境族只消费从活动环境反向可达的原始 phi 输入。已退出的代际仍可
  用于核对具体换代的原始取值，单独的探测读取不能建立环境族。
  恢复与校验共享过滤后的输入，活动汇合、精确退出以及成功 Commit
  的存储转换仍逐一验证。新增扫描随 phase、token 及 phi 边线性增长，
  每个可达 token 入队一次，分配仍受原方法预算。
- 原生回归验证外层回边、内层首次分配、真实换代以及删去活动边证据的
  拒绝。五种独立 SDK O0/O2 场景均由拒绝转为完整，共 600 次 Node
  对照通过，覆盖嵌套、相邻分支、块内闭包、外层 `while`、延迟调用、
  重入和异常身份。已有词法换代与捕获环的固定夹具用本轮二进制复验
  通过。现有 100/200/201/400/800 槽规模检查通过，以本轮可执行文件
  测得 800 槽的工作计数约为 100 槽的 9.9 倍。
- 前 1,159 条复扫为 1,146 完整、9 仅结构、4 拒绝。1,146 份既有源码
  及两类位置文件逐字节相同，只有第 1,086 条的拒绝原因更新。两个真实
  换代现在都能证明。内层槽 0 在 PC 1466 恢复后被 PC 1468 读取，需要
  保留跨轮值。携带绑定目前只允许输出到 JavaScript 模块，当前记录
  需要 ArkTS。下一步须复用原储存和生命周期证明，验证能够保留实际
  读取、捕获与 TDZ 行为的 ArkTS 表示。证据位于
  `ordered-920-999/{1086-renewal,verified1159-active-renewal-comparison.json}`。

## 第 1,086 条的 ArkTS 携带绑定和命名 TDZ（2026-11-22）

- 共性在于已有携带绑定证明只接到 JavaScript 模块输出。第 1,086 条
  的环境族和跨轮读写通过证明后，惰性导入仍要求输出 ETS。携带绑定
  在 JS 和 ArkTS 均复用同一份活动环境族、绑定身份、写入时序和寿命
  证明，仅当完整模块归属已证实才允许输出。记录层在原有树统计时
  确定包含共享模块、惰性导入或 Sendable 的目标语法，再交给打印器。
- 前一轮环境修复解决的是错误归族，未覆盖已证实的绑定如何输出。
  原 JS 命名 TDZ 表达式依赖类自引用，SDK 类型检查会拒绝。ArkTS
  用私有闭包读取同名、尚未初始化的词法绑定，让 VM 抛出原生错误，
  不读取可被替换的全局构造器。生成的闭包和调用位于输出语法层，
  不参与消除 TDZ 检查，不改变函数对实际捕获槽的读取。
- 独立 SDK O0/O2 夹具覆盖首次未初始化、已初始化的 undefined、
  后续跨轮携带值、延迟与重入调用、用户异常及辅助名冲突。原样 ETS
  回编并反汇编保留命名 TDZ 指令，Node 惰性导入适配下的 128 次行为
  对照以及 13 项携带绑定、TDZ、惰性导入和 Sendable 测试通过。
  实际完整 ETS 通过 SDK O0/O2 回编，依赖替身下的标题栏回调检验了
  内外层代际、延迟读取、接收者、异常身份和 QuickFix 返回；尚无
  原应用设备执行证据。
- 前 1,159 条同输入顺序复扫为 1,147 完整、9 仅结构、3 拒绝。唯一
  状态变更是第 1,086 条恢复完整 ETS。原有 1,146 份源码和两类位置
  文件均逐字节相同。下一条是第 1,119 条方法 4154841 PC 111 的求值
  归属问题。证据位于
  `ordered-920-999/{1086-renewal,verified1159-arkts-carry-comparison.json}`。

## 第 1,119 条的选择表达式与临时值使用顺序（2026-11-22）

- `CSStatisticsUtils` 方法 4154841 在 PC 111 读取动态属性，其多次引用
  的值由 PC 123 的第一个命名属性读取保存。PC 177 的另一引用进入两层
  已合成的选择表达式。两段分别作为 PC 235 的左、右操作数内联，
  后续共同到达 PC 432 的根。临时值的计划校验只遍历普通内联和保存
  边，将选择 PC 187/226 当成独立根，先访问实际位于右侧的 PC 177，
  因此报告保存前读取。
- 用 SDK 独立编译包含 `record[key]`、连续字符串拼接和两个 `??`
  操作数的样例，O0 在动态属性读取的 PC 24 给出同一义务失败，
  O2 导出完整源。共享机制需要按实际消费者位置组合已证明的选择、
  分支内求值及普通内联。类似场景包括参数列表、选择嵌套和有写入
  副作用的操作数。验收应覆盖只在一臂写入而另一臂读取、保存前
  抛错和分支外读取这些反例。
- 当前只有定位证据，尚未发布第 1,119 条源码。指令与实际消费者链见
  `ordered-920-999/1119-evaluation/` 下的 `instructions.json`、
  `trace-chain.log` 和 `composed-snapshot-O0.trace`。

### 第 1,119 条的恢复与验证

- 临时值的首次读取校验复用已验证的选择区域。选出的 phi 在实际操作数
  位置遍历，分支的后续判定和选择臂的内联表达式随其所属选择一起遍历。
  历史校验只识别普通内联边和保存边，所以把 PC 177 的分支读取提前；
  只挂接选择根还会提前第二次判空。选择覆盖证明提供条件路径与入边，
  保存校验沿相同归属核对访问顺序，并检查挂接的操作恰好访问一次。
  每次校验使用线性索引，复用已生成的选择区域。
- SDK O0/O2 的拼接、参数、嵌套条件和单臂赋值样例共 576 次 Node
  行为对照通过，覆盖 getter 次数、接收者、键和字符串转换、null 与
  undefined、保存前抛错及分支外读取。实际 `CSStatisticsUtils.ets`
  原样通过 SDK O0/O2 回编。依赖替身下两个原失败方法通过 12 项实际
  源码执行检查，含多条输入、可选 Map 接收者、抛错及 QuickFix。
  验证范围是 SDK 回编和受控运行。
- 14 项定向 CTest 中 12 项通过，`eager_snapshot_test` 及依赖该
  可执行文件的源码测试在基线和当前均触发同一保存数量断言。独立 O0
  规模探针的 200、201、400 组均导出完整，当前分别约 0.16、0.16、
  0.39 秒。800 组在基线和当前均返回方法内存限制。
- 前 1,159 条同输入顺序复扫为 1,148 完整、9 仅结构、2 拒绝。唯一
  变化是第 1,119 条恢复，原有 1,147 份完整源码及两类位置表逐字节
  一致。下一条是第 1,134 条 `Env` 的类初始化前读取证明。证据见
  `ordered-920-999/{1119-evaluation,verified1159-composed-snapshots-final-comparison.json}`。

## 第 1,134 条的异步类捕获读取（2026-11-22）

- `Env` 的 `AntUIEnv.getUIContext`（4161357）在 PC 4 从类环境槽
  0 读取，PC 8 检查 Hole。async 规范化移除标准拒绝协议后，捕获的
  绑定要求为 `SourceAccess`。分阶段输入仍保留同版本的读 1、检查
  3 与成功 Commit 7。旧类校验把捕获要求当作配对证据，提前拒绝。
  先前的类作用域修复解决的是绑定身份或发布时机，没覆盖此处的配对。
- 类初始化消费者按原读取操作和结果身份复用分阶段输入持有的
  `GuardedReads`。共享分析已核对正常和异常路径、读取支配、原始
  Handler 和成功 Commit。缺证据时仍拒绝；普通输入沿用自身的守卫
  校验。该机制也适用于有用户 catch 和多次读取的类成员及其后代，
  对每次捕获读取按已排序索引查询，省去类阶段重新建立效果顺序。
- 旧版本拒绝的两个独立 SDK O0/O2 异步类样例现均完整导出。16 次
  Node 对照涵盖脱离原接收者调用、静态 self、await 后读取、getter
  与调用抛错、Promise 拒绝和用户 catch。23 项定向 CTest 通过，含
  缺失或篡改守卫证据、外层 TDZ 和类初始化规模用例。实际 `Env.ets`
  原样通过 SDK O0/O2 回编，依赖替身下有关窗口选择和异步错误传播的
  7 项检查通过。
- 前 1,159 条同输入顺序复扫为 1,149 完整、9 仅结构、1 拒绝。第
  1,134 条是唯一状态变化，原有 1,148 份源码及两类位置文件逐字节
  一致。第 1,159 条 `Button` 的捕获证明仍待处理。证据见
  `ordered-920-999/{1134-class-self,verified1159-class-guard-comparison.json}`。

## 第 1,159 条的延后初始化与后续写入（2026-11-22）

- `Button` 的 `AntUI`（4202088）在 PC 0 分配槽 0，在 PC 9 创建
  `loadingColor`。子函数 4203279 的 PC 66/70 读取并检查该槽。
  父方法 PC 65 写入实际 undefined，PC 95/97 在更新前检查槽，
  PC 103 再写新值。原捕获入场证明在创建与首次写入跨块时要求只有
  一条写入，没有表达首次初始化成功和后续普通更新的区别。
- 独立 O0/O2 编译的 `mutable-deferred.js` 已复现同一
  `ScopeError::kInitialization`，包含闭包在初始化前可能由外部调用、
  初始化后条件更新以及延迟读取。后续恢复须证明同一次环境分配下的
  首次成功初始化，并在早调、初始化抛错、后续写入和回边上分别
  核对实际可见值。证据位于 `ordered-920-999/1159-capture/`。

### 第 1,159 条的恢复与验证

- 捕获入场复用普通局部分析生成的初始化支配区域。循环和非循环
  路径共用一次归并，保留每个区域覆盖的写入数。只有单个区域覆盖
  同一槽的全部写入且分配先于创建和初始化，才指定该区域的 store
  为延后声明。两个互斥初始化或伪造的后一次写入不能代替这个声明。
  前期工作 IR 已支持首次 store 加后续更新，这次把同一语义接到
  更早的捕获入场阶段。区域构建沿现有排序，按槽查询为对数复杂度。
- 合并延后声明时，对已存在且被本次捕获请求的 store 在当前图复核
  一次。重复请求共用该结果；分配或存储归属被篡改会拒绝。工作 IR
  和树仍核对真实 store、词法作用域和循环激活。
- SDK O0/O2 的 64 次独立对照覆盖闭包早调、初始化为真实 undefined、
  初始化表达式重入或抛错、更新失败后保留旧值、延迟读取与对象身份。
  按已有原生 TDZ 契约比较异常类型和时机。200/201/400/800 次后续写入
  用同一次初始化的规模探针均完成导出和执行。27 项定向 CTest 通过。
  实际 `Button.ets` 原样通过 SDK O0/O2 回编，并在依赖替身下验证了
  元素枚举的捕获身份、外部替换、属性更新、错误传播及 QuickFix。
- 前 1,159 条同输入顺序复扫为 1,150 完整、9 仅结构，原有 1,149
  份完整源码和两类位置文件逐字节一致。原顺序接续的 80 条独立扫描
  为 76 完整、4 拒绝，最早拒绝为第 1,171 条 `DialogManager`。
  证据见 `ordered-920-999/verified1159-dominating-init-comparison.json`、
  `1159-capture/` 及 `ordered-1160-1239/baseline/manifest.json`。

## 第 1,171 条的分阶段类初始化器捕获（2026-11-22）

- `DialogManager` 的静态初始化器 4225384 在创建者 4224274 中已通过
  类自身绑定与初始化顺序验证，但构造队列管理器还依赖外层槽。旧类
  封闭层只解析普通流程的外层捕获，分阶段创建者一律拒绝外层读取。
  第 1,134 条曾修复子方法守卫证明的传递，这次缺口发生在创建点
  和外层绑定交给源码符号的接口。
- 用实际创建操作的 Before 阶段复用普通分阶段闭包绑定器，复核文件
  创建点、当前存储及初始化义务。之后与普通流程共用同一套槽到源码
  符号映射和声明兑现校验。`outer_tdz` 的真实未初始化读取仍由
  原保护关卡拒绝。普通与分阶段输入都通过类初始化器的同一发布校验。
- SDK O0/O2 基线在模块样例复现捕获封闭拒绝，修复后模块与嵌套
  工厂均完整，4 组对照验证类 self、外层初值与后续写入、分别创建
  的实例以及用户 catch 的异常身份。25 项定向 CTest 通过。实际
  ETS 原样通过 SDK O0/O2 回编及依赖替身下的队列测试，包括静态
  创建、FIFO、任务拒绝后继续、重置和 QuickFix。
- 返回对象同时携带局部类及捕获了同一槽的写入方法时，O0/O2
  已越过上述捕获校验，仍需补全 `TreeSemanticError::kOperand`
  的源码对应。样例为 `1171-enclosure/phased_nested.js`。
- 前 1,239 条同输入顺序复扫为 1,227 完整、9 仅结构、3 拒绝，相对
  上一版合并基线只有第 1,171 条状态改变，原 1,226 份源码及两类
  位置文件逐字节一致。下一条是第 1,187 条 `NumberKeyboard` 的
  成员调用引用证明。证据见 `ordered-1160-1239/` 下的
  `phased-class-capture-comparison.json` 和 `1171-enclosure/`。

## 第 1,187 条的成员调用与条件算术参数（2026-11-22）

- `NumberKeyboard` 的箭头方法 4250023 在 PC 204 读取成员函数，
  保存于寄存器 1。参数跨多个空值选择和算术操作，PC 357 的
  `mul2` 形成最终参数，PC 364 的 `callthis1` 使用最初的
  成员值与接收者。求值计划把成员读保留为跨区域临时值，最终
  调用校验缺少已证实的内联成员引用。
- 独立样例 `receiver.resize((condition ? left + optional : right +
  optional * (amount ?? 0)) * (scale ?? 1))` 的 SDK O0/O2 均复现
  `CallReferenceError::kNotInline`。需要核对现有成员引用证明
  能否跨算术组合承接这些选择，并验证读取成员早于参数求值、
  参数的短路与强制转换、异常顺序和原接收者。证据位于
  `ordered-1160-1239/1187-reference/`。
- 7 个缩减样例分别以 SDK O0/O2 编译。两到三个独立选择的结果在同一
  条件分支内经算术组合时，外层条件缺少一条可证明的值路径，成员引用
  规划只收到已经识别的内层选择。原记录也在外层分支 25 的一侧缺少
  值路径。去掉外部乘法和 `scale ?? 1` 仍复现。
- 每个外层分支只留下一个选择时，外层条件已识别，且选择已进入成员
  引用候选，后续仍在 `EvaluationError` 5、义务 14 处拒绝。去掉成员
  调用、去掉外层条件、让选择结果作为下一个选择的测试值这三个变体
  均生成完整源码。对它们的 O0/O2 输出做了 1,584 组 Node 源码对照，
  验证求值顺序、强制转换、接收者和异常身份。移除临时诊断后重建，
  14 份样例和原记录的产物与诊断运行逐字节一致。
- 共同修复需让分支内多个选择沿实际操作依赖进入同一条值路径，把分支
  控制边与效果顺序交给同一套成员引用证明。再用单选择变体验证该证明
  交接给求值校验后仍成立。上述基线原记录仍拒绝，样例及复测证据位于
  `1187-reference/` 下的 `generality/` 和 `clean-replay/`。
- 已恢复该记录。用精确的原始 phi 输入和成员参数归属提议待证明的表达式臂，
  复用构造臂的覆盖校验。分支内有共同求值根的多个选择沿独占普通控制路径
  进入同一求值区间，按实际使用关系和作用域验证全部事件。普通成员引用
  保留已经独立校验过的分支内证明，复核再次确认同一批归属。取值、强制
  转换、getter、异常和原接收者均由现有区间与构树校验约束。
- 6 组 SDK 输入的 O0/O2 输出通过 10,368 组 Node 对照，覆盖分支内一到
  三个选择、汇合后的空值选择以及直接返回和没有外层条件的对照。O2 串行
  组合从 4 到 400 个选择均生成完整源码，200/201/400 个选择的单记录
  CLI 本次分别约为 61/61/128 毫秒。带用户 catch 的样例仍以
  `CallReferenceError::kNotInline` 拒绝，分阶段求值需要证明同一组
  分支依赖、Before/Commit 与处理器的对应。证据见
  `1187-reference/scoped-growth/comparison.json` 和
  `sibling-in-arm-protected-sdk-O{0,2}/manifest.json`。
- 定向 CTest 通过 15/17。`literal_arm_view_test` 和
  `logical_reference_routes_test` 在 c8e2f2b5 基线复现相同的断言失败。
  前 1,239 条复扫为 1,229 完整、9 仅结构、1 拒绝，只改变第 1,187 条
  和第 1,193 条 `DragLoadingList` 的状态。后者是普通成员引用未保留
  独立分支证明的同类问题。两份生成 ETS 原样通过 SDK O0/O2 回编，
  原 1,227 份源码及两类位置文件逐字节一致。证据见
  `ordered-1160-1239/scoped-argument-final-1239-comparison.json`
  和 `scoped-argument-ctest.log`。

## 第 1,188 条的捕获参数默认值（2026-11-22）

- `NumberKeyboardWithoutSubmit` 的 `buttonBuilder` 方法 4253778
  在 PC 26 判断第二个参数是否为 undefined。缺省分支从保存了接收者的
  本地词法槽读取 `this`，连续读两个属性，把值写回第二个参数的词法槽。
  `CellParameterDefaultError::kOuterBinding` 出自初始化器分类，当前
  只承接带 TDZ 检查的外层槽读取、函数创建和空容器创建。
- SDK O0/O2 分别复现读取接收者、前序参数或模块绑定的属性作为默认值，
  且默认参数被闭包捕获的三个变体。不捕获同一默认参数的对照完整生成源码，
  通过 24 组 Node 对照，涵盖省略、显式 undefined/null、getter 异常和
  `Function.length`。基线复现和对照位于 `ordered-1160-1239/1188-default/`。
- 已恢复该记录。普通参数表达式证书同时标识原始入参存储、缺省测试和
  成功写回。根据已验证的槽身份和初始化顺序，将私有槽的读取绑定到原
  接收者、`new.target` 或已初始化的前序形式参数。初始化区间继续使用
  现有表达式和异常验算，残余函数只在进入函数体后为闭包保存已初始化
  的形式参数。保留初始化动作可以跨测试路径上的单入单出块；证明使用
  控制路径、槽和操作的身份。涉及后序参数读取的 O0/O2 变体仍拒绝，
  其初始化时机及原始 TDZ 行为需要单独证明。
- 7 组 O0/O2 样例通过 280 组 Node 对照。覆盖接收者、前序参数、
  后置无默认值参数、模块绑定、多个连续默认值、带接收者的调用和
  `new.target`。31 项默认值、参数和捕获相关 CTest 全部通过。
  生成的完整 ETS 原样通过 SDK O0/O2 回编。对实际 `buttonBuilder`
  的 5 组 UI 替身测试验证了样式 getter、异常、捕获的颜色快照、
  延迟执行的 builder 和按键回调。
- 扩展复核前 1,279 条，得到 1,270 完整、9 仅结构、0 拒绝。
  前 1,239 条中只有第 1,188 条状态改变，原有 1,229 份完整源码和
  两类位置文件逐字节一致。第 1,280 至 1,319 条另有 40 完整、0 拒绝。
  证据见 `ordered-1240-1279/captured-defaults-1279-comparison.json`
  和 `ordered-1280-1319/captured-defaults-continuation-summary.json`。
- 大量捕获参数的性能探针在 200/201/400 个默认值时分别约为
  353/355/1454 毫秒，800 个时触发类型化内存限制。400 个时的采样热点
  位于通用的值状态和活跃性分析，涉及 `BuildFlowValueStates` 和
  `LiveBindings`。证据见 `1188-default/growth/comparison.json` 与
  `400.sample`。大规模活跃绑定的成本仍有待降低。

## 第 1,407 条的分阶段成员引用（2026-11-22）

- 同一输入按原序续扫至 1,439，得到 1,429 完整、9 仅结构、1 拒绝。
  第一条拒绝为 `LoginAccountPageViewModel` 的 `loadNavParams`
  方法 4511248。前一调用在 PC 258 得出参数候选，PC 264 和 268
  读取并检查模块绑定，PC 274 读取成员，PC 284 与 290 测试空值，
  PC 299 以原接收者调用。起始调用、成员读取和最后调用都进入 PC 355
  的同一用户处理器。
- 诊断确认空值选择拥有完整的 phi 与唯一实参使用，并通过分阶段成员
  引用的局部前缀及选臂校验。随后该候选在联合发布中未保留，最终以
  `CallReferenceError::kNotInline` 拒绝。普通流和有 catch 的缩减
  变体覆盖参数接收者、eager/lazy 模块绑定、前置调用与后续成员调用，
  合计 28 次 SDK O0/O2 运行均生成完整源码。诊断及缩减样例位于
  `ordered-1400-1439/1407-reference/`。
- 已恢复该记录。PC 195 的前置选择在成员读取前已经完成，后续纯谓词
  只使用它留下的值。旧的双向发布依赖仍要求把原位置的选择一起移动，
  其 `CallRouteGate::kLaterCatch` 拒绝连带移除了 PC 299 已通过检查
  的成员引用。现在依据同一份保留绑定和 Commit 可用性证明，让前置
  选择维持原位置。成员读取之后才完成的选择继续使用成组求值和异常
  校验。与源语法、成员名和记录身份无关。
- 条件、常量分支、可选访问、switch 和调用接续五个 O2 缩减样例由
  拒绝变为完整。新增回归通过 1,320 组 Node 对照，涵盖 getter 读取前
  后的值、接收者及抛出顺序。引用区间内真正嵌套选择的 O2 样例通过，
  对应 O0 样例仍在前缀事件校验拒绝。定向 CTest 通过 31/33，
  `decision_selection_prefix_test` 与 `guarded_reference_arms_test`
  在 8216e9a0 基线复现相同失败。
- 真实生成模块通过 Node 语法检查，`loadNavParams` 的 80 组依赖替身
  测试通过。SDK 的 JS 解析器拒绝带引号的导出别名，测试副本将该模块
  的五个合法标识符别名改为等价裸标识符后通过 O0/O2 回编。前 1,439
  条复扫为 1,430 完整、9 仅结构、0 拒绝，原 1,429 份完整源码及两类
  位置文件逐字节一致。证据见
  `ordered-1400-1439/retained-reference-1439-comparison.json`。

## 第 1,467 条的构造器入口绑定（2026-11-22）

- 续扫至 1,479，得到 1,468 完整、9 仅结构、2 拒绝。第一处为
  `LoginVerifyPwdViewModel` 的派生构造器 4607762。另一处在
  第 1,477 条 `RootPage`。统计见
  `ordered-1440-1479/through-1479-summary.json`。
- 拒绝发生在树构建的函数自身绑定校验。构造器 PC 4 将 ABI 的
  `CallableEntry` 存进本地词法槽 2，绑定规划据此要求函数自名，
  构造器的来源合同无法兑现这个绑定。PC 16 的显式 `super` 与后续
  接收者守卫已经越过前面的阶段。检查了构造器和递归创建的 18 个方法，
  解码结果中没有词法槽 2 读取。下一步要由共同的可见性与捕获证明判定
  这个存储是否可消除，并保留有实际观察的槽。
- 独立 SDK O0/O2 样例覆盖显式 `super`、接收者捕获、九个闭包、
  `new.target` 捕获和条件分支内闭包，均生成完整源码。真实记录
  仍拒绝，临时诊断已移除。证据在 `ordered-1440-1479/1467-tree/`
  的 `record-bindings-trace.log` 与 `slot-2-references.json`。
- 后续诊断把入口绑定和捕获接收者拆成了两个可独立复现的约束。临时消除
  PC 4 的写入后，普通路径的 ABI 核对仍把这个操作数算作 `CallableEntry`
  读取。让 ABI 核对使用构树已验证的求值归属后，构造器越过 ABI，随后
  箭头方法 4606979 的词法 `super` 接收者校验失败。诊断确认了实际失败
  方法，记录回执当时定位到族内的另一方法 4607124。
- 接收者槽 1 在 `super` 前写入未初始化的入口值，在 `super` 成功后
  写入已初始化的接收者。族校验把对同一槽的两个显式赋值汇总成一个值，
  因此即使初始化后才创建闭包，也会用前置写入否定后续的捕获读取。
  共同证明需要区分原始写入、实际观察点和可达的初始化成功边，并将同一
  事实传给直接及跨层捕获。提前调用的异常、初始化失败和真实覆盖写入
  仍须保留。
- 四份独立 SDK 样例各以 O0/O2 编译。直接捕获在诊断构建中越过入口
  绑定并复现接收者失败。跨层捕获在原版和诊断构建均复现接收者失败。
  在 `super` 前创建闭包及提前调用的样例在更早阶段拒绝，需分别验证
  创建时机和实际读取时机。Node 验证四份原始样例的 12 次行为，含提前
  调用走捕获异常再执行 `super` 的路径。生产构建已恢复并重跑原始记录
  和八份样例，原始记录仍在构造器入口绑定阶段拒绝。证据在同一目录的
  `probe-receiver-inputs.log`、`lexical-super-probes.json` 和
  `lexical-super-baseline.json`。

### 完整输出与共享证明

- 第 1,467 条 `LoginVerifyPwdViewModel`（4606561）已完整输出。词法槽
  规划在原有访问索引中汇总本地读取与闭包、类成员及签名需求。只有族
  覆盖已建立、普通本地槽无观察且写入只搬运不可变 ABI 可调用对象时，
  才省略写入。复用原始操作的对应关系核对词法存储，普通 ABI 核对消费
  同一份已验证求值计划。已验证透明复制、本地读取、签名绑定需求及伪造
  观察状态的对照。
- 词法 `super` 使用派生构造器原有的接收者初始化和跨闭包写入保全证明。
  以实际创建的捕获及其接收者所有者作为校验输入，避免把创建前的
  写入混入该捕获。直接和跨层捕获的 O0/O2 四份样例均完整输出，Node
  通过 36 组原始与反编译源码对照，覆盖替代 `new.target`、子类、解绑
  调用、getter 求值及异常。提前创建和提前调用的四份样例仍在更早的
  调用表达式阶段拒绝。现有校验仍拒绝证明缺失、所有者不符和后代覆盖。
- 原记录通过 Node 语法检查，并用导入替身验证四种构造器行为，覆盖回调的
  原始 `super.send` 接收者、可选处理器和两个模型分支。前 1,479 条
  复扫为 1,469 条完整、9 条仅结构、1 条拒绝，原 1,468 份完整源码和
  两类位置表逐字节一致。11 项定向 CTest 中 10 项通过，
  `phased_liveness_test` 在原提交与修复后均报 `bad_variant_access`。
  证据在 `ordered-1440-1479/verified-receiver-1479-summary.json` 及
  `1467-tree/login-verify-viewmodel-node.log`。
- 按原序下一处拒绝为第 1,477 条 `RootPage`（4616826）。方法
  4619088 在 PC 272 调用时未能恢复较早的成员引用，调用 op 109、
  属性读取 op 81。原指令见 `1477-member-reference/instructions.jsonl`。

## 第 1,477 条的选择臂接收者检查（2026-11-22）

- `RootPage`（4616826）已完整输出。普通 CFG 中 PC 203 读取成员
  引用，PC 209–219 求值第一参数，第二参数的回退臂在 PC 256 检查
  捕获接收者并在 PC 265 调用，最终 PC 272 消费同一引用。求值证明已将
  PC 256 判为已初始化，选择区域识别仍要求同块出现 `super()` 的 SSA
  结果，因而漏掉跨闭包读取得到的同一事实。
- 选择臂复用已验证的接收者检查归属。只有已证明且无独立动作的
  初始化检查可从选择臂事件覆盖中排除。仍由现有引用证明检查成员
  读取、参数、调用和写回的次序，真实的未初始化接收者继续拒绝。
- API 18 O0/O2 的回退值、独立条件、返回、赋值和连续两次调用共 8 份
  复现全部完整输出，另外 10 份对照均完整。Node 行为对照 216 组，
  涵盖保留值、`null`、`undefined`、第一参数更换成员、getter 抛错、
  原始接收者和赋值。原记录通过 Node 语法检查。新增的 SDK 回归在
  原版复现 `CallReferenceError::kNotInline`。12 项定向 CTest 通过
  11 项，`logical_reference_routes_test.cc:93` 在原版和修复后均失败。
- 前 1,519 条仅 `RootPage` 的记录回执变化，原 1,469 份完整源码、入口
  和方法位置文件逐字节相同。证据见
  `ordered-1440-1479/checked-guard-1519-summary.json` 和
  `1477-member-reference/checked-guard-node.log`。
- 按原序续扫至 1,679 条，得到 1,665 条完整、9 条仅结构、5 条拒绝。
  前 1,642 条无拒绝。下一处是第 1,643 条 `AlogUtil`（4782237）
  的方法 4782563，迭代器关闭入口校验拒绝，保护体 PC 496、handler
  PC 527。顺序及回执见 `ordered-1600-1679/through-1679-summary.json`。

### 第 1,643 条的迭代步进身份

- 方法 4782563 在 PC 136 获取迭代器，PC 140 读取缓存的 `next`。正常
  入边把它传给 PC 151；PC 520 的关闭调用抛错后，handler 经 PC 638
  和回边也能抵达 PC 151，此时被调值可能来自 PC 501 读取的 `.return`。
  锁定的前端 `base/iterators.cpp` 在关闭时复用缓存方法槽。关闭入口按已验证
  的迭代器身份沿 SSA 复制、合流追踪两种来源，准确标记不稳定的步进调用。
  稳定步进仍由原证明处理。新诊断不授予原生循环的发射权限。
- 共因是关闭动作异常退出后，控制路径回到仍读取缓存方法的循环，而该槽可能已
  被复用。退出循环的 `break`、`return`、handler 继续迭代和嵌套 handler
  均独立编译验证。O0/O2 共 8 份类样例标记原始步进 PC 和显式成员缺口，
  其余成员可运行。无内部 handler 和 handler 在循环外的 4 份对照完整输出。
  两种来源都经同一分析传播。完整恢复仍需表示可替换的缓存调用、原始接收者和
  精确异常出口，可用关闭 getter 或调用抛错后重入循环的自定义迭代器验证。
- 方法 4782563 可安全保留为缺口，真实 `AlogUtil` 随后拒绝于另一方法
  `getMethodName`（4782592）的不可用表达式，尚未发布部分源码。复跑前
  1,679 条得到 1,665 条完整、9 条仅结构、5 条拒绝。原有完整源码和两类
  位置文件全部逐字节一致，只有第 1,643 条的诊断改变。14 项定向 CTest
  通过。证据见 `ordered-1600-1679/advance-1679-summary.json` 及
  `1643-close-entry/` 的 `probe-ssa.log`、`advance-probes.json`、
  `advance-ctest.log` 和 `partial-advance/manifest.json`。

### 第 1,643 条的关闭复制与异常快照

- `getMethodName`（4782592）里，关闭拥有 PC 545 的复制指令，复制结果
  却沿 PC 552 到 PC 586 的普通边传给源码可观察的合流。旧分析在关闭指令
  处停止追溯复制来源，遗漏源合流的存储。求值规划现在跨无副作用的复制保留
  实际依赖。若相同 SSA 值的普通存储已保留，复用该存储作为复制的读值来源。
  求值规划复用迭代身份分析的规范值索引。独立验证
  重建索引，并拒绝把步进接收者替换成步进结果的变更。
- API 18 O0/O2 实编译覆盖 `continue`、分支返回、`break`、`throw` 及跨轮
  写入，验证外层 handler 是否读取最后保存的值。读取保存值的样例到达后续
  快照约束，改读异常对象的 10 份对照完整输出，Node 比较迭代器获取、步进、
  读取、关闭、异常及返回轨迹。既有带标签 `continue outer` 的运输回归通过，
  覆盖 3,456 组行为比较。18 项定向 CTest 通过，证据见
  `1643-close-entry/copy-identity-ctest.log`。
- 树构建按已有验证器的原始 Before 位点发射获取迭代器的快照。剩余异常
  快照从实际边映回原始 PC。实编译样例的下一处在缓存 `next` 的读取；真实
  记录在 PC 183 的编译器生成再抛出，需把边 148 上的普通值交给 PC 593 的外层
  handler。仍缺为同一源码结构中的原生异常事件放置原始边快照的共同证明。
  转发相同异常对象的证书需连同原 handler、槽位值和所有可达入口核对；用
  关闭抛错、步进抛错和跨轮改变值在同一外层 catch 的组合验证。真实记录仍
  拒绝，证据见 `1643-close-entry/copy-safety-targets/manifest.json`。
- 复跑前 1,679 条得到 1,665 条完整、9 条仅结构、5 条拒绝。原有完整
  源码和两类位置表逐字节一致，包括第 328、962 条。只有第 1,643 条的
  失败诊断改变。证据见 `ordered-1600-1679/copy-identity-1679-summary.json`。

### 第 1,643 条的再抛出状态

- `getMethodName` 的编译器生成 catch 经 PC 183 把同一异常对象抛给 PC 593。
  外层 catch 同时读取按入边变化的局部值。原转发证明只比较异常对象及目标，
  把原本发射该槽快照的 Before 位点折叠了。统一转发分析现在复用 SSA 身份索引
  判断外层 catch 合流是否依入边选值。若独立的再抛出处理器拥有这条快照边，且
  保护体、处理器与已归属的关闭阶段无重叠，保留原作用域并由常规快照机制发射。
  发射和独立控制校验都消费该分类。相同 SSA 值通过不同寄存器传输的情况仍
  复用转发证书。真实同类方法 4782650 的外层 catch 含这种同一值合流。
- API 18 O0/O2 的顺序 try、分支独立 try、嵌套再抛出共 6 份此前拒绝的
  样例完整恢复。另 6 份读取异常对象的对照完整输出，Node 验证 624 组包括
  前置调用失败、保存后失败、迭代步进和关闭失败的轨迹。循环后和循环内的
  再抛出变体仍能暴露原生事件快照缺口。19 项定向 CTest 通过，证据见
  `1643-close-entry/forward-state-ctest.log` 及 `rethrow-variants/state-summary.json`。
- 真实 `getMethodName` 越过 PC 183，当前拒绝位于 PC 198 读取缓存 `next`。
  PC 194、198、209、214、217、229 所需外层快照都指向同一原始值 PC 80，
  关闭路径 PC 584、588 则携带合流值。现有结果 Commit 快照分析已在
  同批 O0/O2 实编译样例识别一个关闭槽的两次写入，真实方法的两个槽尚无
  完整写入证明。后续投影需同时核对原生迭代入口、续轮和关闭路径是否把各边
  对应的值送达外层 catch。证据见 `1643-close-entry/native-stage-evidence-actual.log`
  以及 `native-stage-evidence-o0.log`、`native-stage-evidence-o2.log`。
- 前 1,679 条复跑后仍为 1,665 条完整、9 条仅结构、5 条拒绝。1,665 份源码
  及两类位置表逐字节一致，只有 `AlogUtil` 的诊断推进。
  比较见 `ordered-1600-1679/forward-state-1679-summary.json`。

### 第 1,643 条的原生迭代快照

- 迭代器获取、读取缓存的 `next`、步进和读取结果共用源码的原生循环，旧快照
  发射器仍按每个字节码事件要求独立语句。新的分组复用已有的异常快照签名。只有
  每个具备异常出口的原生事件都需要同一槽位和同一操作数，才在获取迭代器前保存。
  原始异常边全部保留在覆盖关系中。源码流校验从已映射的真实原生事件查询到达
  定义，核对续轮、派发位置和写入次数。初始循环校验沿原始 staging 绑定传入
  私有槽，仍由共同的 cell 可见性分析检查逃逸。
- 空循环、有 `continue`、条件进入、串行两个循环和循环内嵌套 catch 的
  10 份 O0/O2 复现完整输出。Node 对照 560 组覆盖首次及随后步进、第二个
  循环独立取值和异常前后变量可见性。回边修改值的两份对照保留原始异常边
  拒绝，继续等待按轮写入的证明。24 项定向 CTest 通过，记录见
  `1643-close-entry/native-snapshot-probes/native-ctest.log`。
- 真实 `getMethodName` 从 PC 198 推进到 PC 472。关闭证书把 PC 472 标为
  已证明不会抛出的比较，边 414 在完整关闭结果关系中不可达。PC 487、489
  的异常边仍可达，且同样需要内部包围 handler 的局部值。后续使用关闭证书
  分别核对不可达边与实际关闭异常所需的状态。证据见
  `1643-close-entry/native-snapshot-probes/close-edge-actual.log`。
- 前 1,679 条复跑为 1,665 条完整、9 条仅结构、5 条拒绝。原有完整源码和两类
  位置表逐字节一致，只有 `AlogUtil` 的诊断变化。
  比较见 `ordered-1600-1679/native-state-1679-summary.json`。

### 第 1,643 条的关闭异常边

1. **根因是否共用。** 关闭结果关系已经排除了私有哨兵比较的抛出边，原始边的
   独立快照仍参加构树覆盖。异常边落到另一关闭区域时也有同样的覆盖义务。
   真实 `getMethodName` 的 PC 472 就是这种比较，目标边为 414。
2. **哪里还会触发。** API 12 和 18 的 O0/O2 各编译提前返回、嵌套 catch 再抛出、
   两个出口、复合条件和 `break`。20 份样例的首个失败从比较边推进到同一
   handler 的真实显式抛出边。证据覆盖独立快照和异常边归属阶段。
3. **哪些前提下可直接复用。** 每个覆盖原始 Before 事件的关闭证明都必须确认
   比较不会抛出或该事件不可达。任何已证明可达的完成出口或恢复端口都保留
   原始快照义务。上面的显式抛出是反例，共用前缀快照和结果保存仍沿各自覆盖
   关系校验。20 份样例仍有后续缺口，暂无完整源码行为证据。
4. **是否由同一机制覆盖。** 关闭结果关系负责判断可达性，`IndexExitCopies`
   把结论投影到原始单边快照。发射、边归属和覆盖校验消费同一映射。真实
   `getMethodName` 推进到 PC 487，下一步需证明各个实际关闭入口如何把正确的
   局部值交给 handler。PC 487 和 489 的原始边是代表样例。

- 25 项定向 CTest 通过。新增断言在上一版因比较边仍是首个缺口而失败。
  前 1,679 条仍为 1,665 条完整、9 条仅结构、5 条拒绝。1,665 份源码和两类
  位置表逐字节一致，只有 `AlogUtil` 的诊断变化。记录见
  `1643-close-entry/native-snapshot-probes/close-excluded-ctest.log`、
  `1643-close-entry/close-comparison-probes/summary.json` 和
  `ordered-1600-1679/close-excluded-1679-summary.json`。

### 第 1,643 条的关闭异常路由

1. **根因是否共用。** 关闭失败可以先进入同一次迭代的私有清理段，再抵达用户
   catch。原源码流校验只检查中间处理器同属该迭代器，缺少实际目标核对。
   真实 `getMethodName` 的关闭 getter 和调用异常都经 PC 487 进入 PC 543，
   原生结果检查则经 PC 489 进入。后段的 PC 584 和 PC 588 都会派发到用户
   catch PC 593。循环体抛出与关闭失败共享后段，携带的局部值分别来自 PC 80 和
   PC 276。原始入口、出口和槽位见 `1643-close-entry/close-snapshot-routing/actual.log`
   及 `1643-close-entry/native-stage-evidence-actual.log`。
2. **哪里还会触发。** 独立编译的提前返回、双出口、复合条件和嵌套 catch 也能
   产生这种转发。用户 try 样例覆盖正常耗尽、break、return、原有 throw，以及
   getter 抛出、调用抛出和结果为 primitive 的关闭异常。原样、寄存器迁移和
   拆块均验证原始边连接，篡改中间入口或终点均被校验拒绝。
3. **哪些前提下可直接复用。** 已验证的关闭结果必须给出精确原始边。如目标是
   同次迭代的私有清理段，按此边连接对应入口，保守检查其全部可能结果是否汇入
   同一最终目的地。分歧和循环不给出路由。已有的多激活上下文证书继续给出
   其限定路由。目标一致只证明派发，局部值仍须逐入口证明。
4. **是否由同一机制覆盖。** 发射视图从验证过的关闭结果建立端口索引，沿反向
   邻接关系一次归并各入口，源码流验证消费该索引并对照实际 catch 或调用者。
   同一端口重复进入的源码流校验复用现有索引。真实方法仍停在 PC 487，后续要把
   最终 catch 的局部槽沿同一端口关系反解到普通抛出和原生关闭各自的源码入口，
   并校验每个入口读取到的实际定义。

- 26 项定向 CTest 通过，包含带用户 try 的 865 组 Node 行为对照。另对 5 个
  完成端口夹具做基线比较，3 个完整夹具的源码和位置表逐字节一致，Node 对照
  8,376 组，2 个拒绝保留相同原因。前 1,679 条均维持原状态和诊断，完整的
  1,665 份源码及两类位置表逐字节一致。定向证据见
  `1643-close-entry/close-snapshot-routing/final-ctest.log`、`completion-compare.json`
  及 `ordered-1600-1679/close-routes-1679-summary.json`。
- 扩展检查复现基线已有的失败。两条转发变体测试在发射视图之前的副作用断言
  退出，原提交 `24b552dc` 的重建结果相同。一个完成端口拒绝夹具的历史预期与
  当前诊断有差异，基线和本次产物的失败链一致。见同目录
  `forwarding-baseline-ctest.log` 和 `completion-compare.json`。

### 第 1,643 条的关闭异常局部值

1. **根因是否共用。** 清理处理器可用原始入边的 SSA 合流携带局部值，同一用户
   catch 会观察不同值。`getMethodName` 的循环体直接抛出时需 PC 80 的旧值，
   返回触发关闭失败时需 PC 276 的新值。仅知道两条边都到 PC 593 无法确定
   应保存哪个值。
2. **哪里还会触发。** 提前返回、嵌套 catch 再抛出、多个返回出口、复合条件、
   break 和显式 throw 均用 API 12/18、O0/O2 实编译，初值分别为字面量和调用
   返回的对象。48 份源码完整输出，Node 对照 18,144 组，核对观察值、对象与
   异常身份、原生回调顺序及次数。循环回边更新局部值的反例保留原步进阶段
   的拒绝，该情形还需要每轮实际写入点的证明。
3. **哪些前提下可直接复用。** 每条可达终止异常边声明用户 catch 所需的槽，按
   原始端口逆序组成需求。每过一条原始边只做一次并行替换，保留 SSA 版本，
   证明所得值在入口已可用。同一入口的同槽需求须一致，且被省略的私有 Catch
   phi 只允许被已覆盖的传递和透明别名使用。多激活上下文的关闭证书还需接入
   其限定边，循环每轮重新分配的快照及与 finally 的组合待验证。
4. **是否由同一机制覆盖。** 源码发射与独立校验消费同一入口保存计划，普通
   异常在原 Before 写私有槽，正常转移在原生关闭前写。源码流继续用共同的
   活跃性和到达定义核对写入。若一个后续隐式步进也能读到这里刷新的槽，只有
   实际值为同一常量，或两个读取确实来自同一个不可重复的定义，才能共用该槽。
   查询按流点和槽成组，多个原始事件映射到同一源码点时只扫描一次到达集合。

- 26 项定向 CTest 通过，基线在实编译复现的第一条提前返回就未能输出完整
  源码。另以 200、201、400、800 个循环体回调检查发布路径，四份均完整输出，
  对应 CLI 墙钟约 311、309、608、1,272 毫秒。这里只记录该批次墙钟。
- 真实 `getMethodName` 越过 PC 487，记录的首个拒绝改为 `modifyModelMap`
  方法 4782650 的 PC 570。锁定 ISA 将此指令解码为 `callthis0`，引用计划
  拒绝 PC 516 读取后保留的成员引用，原因是 `kCrossRegionValue`。前 1,679 条
  仍为 1,665 条完整、9 条仅结构、5 条拒绝。原完整源码及两类位置表逐字节
  一致，只有 `AlogUtil` 诊断改变。见 `1643-close-entry/entry-snapshot-transport/`
  下的 `final-ctest.log`、`baseline-compiled-test.log`、`scale/summary.json`，
  以及 `ordered-1600-1679/close-transport-final-1679-summary.json`。

### 第 1,643 条的成功 Commit 与实参组合

1. **根因是否共用。** `modifyModelMap` 的 PC 516 和 570 共享接收者、效果
   顺序和处理器，两处需要同一 catch 槽的不同 SSA 值。成功 Commit 阶段已证明
   该槽的写入，构建器也已接纳成员读取。随后校验从较窄的候选入口检查同批另一个
   调用的原生对象实参，拒绝已单独证明执行区间的实参，导致两处组合一起回退。
2. **哪里还会触发。** API 18 的 O0/O2 实编译同时覆盖普通对象、对象内嵌数组
   与多次求值。旧版本在首个调用引用拒绝，新版本完整输出并通过 1,600 次 Node
   比对。覆盖 getter 和每个实参抛出、不可调用值、调用抛出、接收者和对象属性
   描述符，以及实参期间替换成员前后的状态。原有纯实参、复制、拆块与异常反例
   一并复验。多个独立对象实参和含条件分支的对象仍可在引用计划拒绝，需定位其
   各自的选择/初始化区间与异常证明；探查见 `member-reference-570/literal-cases/`。
3. **哪些前提下可直接复用。** 原始消费者确实拥有该操作数，常规吸收或字面量的
   独立执行区间允许组合，且重放证明异常派发、剩余快照、求值顺序及执行次数。
   成功写入仍由原 Commit 所有。相似变体中的异处理器和插入独立可观察操作仍拒绝。
4. **是否由同一机制覆盖。** 构建和复验从共同的操作数归属查询取得候选。复验从
   原始操作数重算归属，再独立重放整个执行区间。求值方案与最终源码验证使用同一
   成功 Commit 保存记录。原生迭代步进与普通异常暂存仍需检查发射归属。

- 17 项定向 CTest 通过。前 1,679 条为 1,665 条完整、9 条仅结构、5 条拒绝；
  原完整源码和两类位置表均逐字节一致。唯一变更为 `AlogUtil` 从 PC 570
  成员引用拒绝推进到 PC 310 的异常边暂存表达式未接入语句树。见
  `ordered-1600-1679/result-saved-shared-edge-1679-summary.json` 和
  `1643-close-entry/member-reference-570/` 的 `red.log`、`focused-ctest.log`、
  `first-census.log`。

### 第 1,643 条的迭代步进快照同值证明

1. **根因是否共用。** `modifyModelMap` 的获取迭代器、缓存 `next`、步进、对象
   检查和读取 `done`、`value` 都向同一处理器提供同一槽。六个不同 SSA 副本
   直接来自同一个合流值。按原操作数比较快照得到不同组，缓存 `next` 的写入
   留在原生语法无法单独发射的位置。独立编译的 O2 条件初始化样例复现同一阶段
   的失败，O0 版本与原有无复制快照用例一并复验。
2. **哪里还会触发。** 条件表达式、显式 `if/else`、保护区域内改写初值及顺序
   两个循环都已覆盖。56 份独立编译探查中，10 份从拒绝变为完整，对这 10 份
   做了 1,020 次 Node 行为比对。常设测试另有 952 次比对，包含获取迭代器、
   缓存及调用 `next`、`done` 和 `value` 抛出及回边真正更新槽的反例。
3. **哪些前提下可直接复用。** 原快照无法共享时，复用已证明的纯复制、同一
   phi/catch 定义和前一物化值的支配关系。只有每个可抛事件的槽、处理器和
   投影后输入一致，且代表值在保存点可用，才能将保存放在原生迭代的获取点。
   两个循环可分别保存不同的值。仍须在每个实际步进复核槽的到达定义。
4. **是否由同一机制覆盖。** 常规调用快照与迭代步进使用同一份支配副本规则。
   迭代路径消费已有身份索引与效果顺序内的支配树。独立校验重建原始边到物理
   保存的关系，树校验每个物理写入一次，再保留各边的路由及到达定义检查。
   循环体回调抛出引起隐式关闭时，另一物理写入也可能抵达步进。独立样例现能
   构树，但恢复流尚未证明两次读取在同一次激活中取到相同的动态值。

- 27 项定向 CTest 有 25 项通过。`for_of_selection_test` 与
  `phase_reference_test` 在基线和修复版重新编译后均触发同一断言。
  200、201、400、800 个受保护调用的四份源码完整输出，CLI 墙钟分别为
  0.38、0.38、0.77、1.56 秒。见 `1643-close-entry/native-snapshot-alias/`
  下的 `final-ctest.log`、`baseline-focused-ctest.log`、`variants-summary.json`、
  `variant-differential.log` 和 `scale/summary.json`。
- 前 1,679 条仍为 1,665 条完整、9 条仅结构、5 条拒绝。原完整源码及两类
  位置表逐字节一致。只有 `AlogUtil` 的诊断变化，越过 PC 310 后移到同方法
  PC 618 的转发抛出。原异常边 475 属于透明转发处理器，目标为普通 catch。
  它需要槽 3，输入是转发处理器的合流值 83，两条入边来自 PC 516 和 PC 570。
  这两条边的槽 2 已有成功 Commit 证明。仍需证明直接转发时槽 3 如何取得对应
  的值，且保持两处抛出所观察的不同状态。边 475 未出现在限定关闭端口的转换中。
  见 `native-snapshot-alias-1679-summary.json`、`actual-edge475-ports.log`
  及 `qualified-forward-copies.log`。

### 第 1,643 条的透明异常转发与已有合流绑定

1. **根因是否共用。** PC 516 和 PC 570 在异常边保留不同的原始副本，沿转发
   处理器汇入值 83，再由 PC 618 交给外层 catch 的值 88。两处最终都指向值 53。
   值 53 是普通合流，支配两处 Catch，且其定义不会经过回边重执行。旧版只把参数
   和操作结果当成现成绑定，所以给两处 Catch 都安排了额外暂存。其中一个暂存随
   透明处理器的控制投影失去发射位置。
2. **哪里还会触发。** API 18 的 O0/O2 实编译覆盖单层转发、多层转发、条件调用、
   带接收者的成员引用和后续 `for…of`。常设回归通过 1,120 次比对，64 个探查
   输入中有 24 个新完整输出，这 24 个通过 2,304 次行为比对。单测固定同一份
   SSA 身份前提，用普通回边、经过异常的重新进入及绕过定义的路径验证必须保留
   各自存储。原先确实随异常边改变值的再抛出样例一并复验。
3. **哪些前提下可直接复用。** 目的 Catch 合流、原始复制链和普通合流根必须
   有同一份 SSA 身份。普通合流值须在 Catch 可用，包含普通和异常边的控制图
   须证明根所在块每次函数调用至多执行一次。即使静态身份一致，可能再次执行的
   定义仍需按实际激活证明。普通非迭代源码路径沿用原来的暂存放置。
4. **是否由同一机制覆盖。** 并行复制与求值别名消费共同的 Catch 合流投影，原始
   入边和复制条目仍保留。各自的校验从原图复核身份和执行条件，构建复用已检查的
   支配树，循环判定复用源码流使用的 SCC 算法。关闭内部的普通合流本轮仍保留
   原边，需要接入其隐式边的定义及用值证明。

- 25 项定向 CTest 通过。200、201、400、800 个受保护调用的编译样例均完整，
  CLI 墙钟为 0.11、0.11、0.19、0.35 秒。真实前 1,679 条仍为 1,665 条
  完整、9 条仅结构、5 条拒绝。此前完整的源码和两类位置表逐字节一致。
  `AlogUtil` 的首个拒绝推进到 PC 2613 的正常跳转，原始边 1927 位于隐式关闭
  内部，普通合流 56 的两个入边也均指向值 53。参见
  `forwarded-catch-618-1679-summary.json` 及 `1643-close-entry/forwarded-catch-618/`
  下的 `final-ctest.log`、`variant-differential.log`、`actual-close-transport.log`
  和 `scale/summary.json`。

### 第 1,643 条的隐式迭代器关闭与普通合流绑定

1. **根因是否共用。** PC 2613 的正常边 1927 位于已证明的隐式关闭范围内，
   合流输入与前一轮的 Catch 合流同样指向已有绑定 53。控制投影由原生关闭接管后，
   此边上的额外暂存也失去了源码发射位置。前一轮只为 Catch 合流提供了复用证明，
   这次补上普通边消费同一证明的入口。
2. **哪里还会触发。** API 18 的 O0/O2 实编译覆盖条件表达式和显式 `if/else`
   产生的稳定值、`break` 关闭及外层 catch 观察。624 次行为比对覆盖正常退出、
   初始化异常、`next` 异常、`return` 属性读取或调用异常。72 个编译探查中有
   3 个从拒绝变为完整，代表性的恢复行为由常设差分回归验证。
3. **哪些前提下可直接复用。** 普通合流位于已证明的原生关闭范围内，它与外部
   已有绑定具有相同的 SSA 身份，绑定定义支配合流且一次函数激活中至多执行一次。
   单测覆盖普通回边、异常重入、绕过定义以及绑定属于关闭内部或迭代协议的情形，
   这些情况仍保留独立存储。普通可见合流仍走既有复制计划。
4. **是否由同一机制覆盖。** 关闭所有权证明提供范围，求值规划将范围事实附到原始
   合流用值。求值和并行复制共享 `IndexNativePhiAliases` 的身份、支配和执行次数
   判定，校验复核其前提并保留原始入边与复制条目。剩余 `getFileName` 的 PC 151
   是另一项证明缺口。同一个调用点的被调用值可沿初次进入路径来自 `.next`，也可
   沿异常重入路径来自 `.return`。后续需按每条进入路径证明调用身份、接收者和
   异常派发，使用嵌套退出及重入的实编译样例核对。

- Release 构建通过，25 项定向 CTest 通过。前 1,679 条按原序复验得到 1,665 条
  完整、9 条仅结构、4 条拒绝和 1 条部分恢复。此前完整的源码及两类位置表逐字节
  一致。`AlogUtil` 现以 `INCOMPLETE` 导出包含 `modifyModelMap` 的源码，通过
  `node --check`，清单仅记录 `getFileName` 被省略。证据见
  `internal-close-2613-1679-summary.json` 和 `1643-close-entry/internal-close-2613/`
  下的 `final-ctest.log`、`final-differential.log`、`variants-summary.json` 与
  `reentry-diagnostic.log`。

### 第 1,643 条的显式迭代重入行为

1. **根因是否共用。** `getFileName` 的 `.return` 读取在 PC 501，成功后 PC 505
   改写缓存方法，PC 520 的调用失败可由内部 handler 恢复并回到 PC 151。读取
   抛错时保留旧的 `.next`，调用或对象检查抛错时保留新的 `.return`。缓存定义来自
   不同成功边，差异可由调用次数、接收者、异常身份和最终值观察。
2. **哪里还会触发。** SDK O0/O2 实编译涵盖 `return`、`break`、内部 catch 后
   `continue`、嵌套 catch，以及没有内部 catch 和只在循环外捕获的对照。新回归在
   Node 中从 SDK 反汇编独立回放该夹具的方法，按原 catch 表顺序处理异常。96 组
   对照包括 getter 抛错、调用抛错、非对象结果、再次调用失败、重入后再次尝试离开、
   `undefined`、`null` 和正常关闭。这些是夹具指令回放和源码行为比对。
3. **哪些前提下可直接复用。** 显式 `while` 参考模型用同一个可写方法绑定和关闭
   状态，跟随原始异常范围，64 组内部重入对照与指令回放一致。关闭 getter 失败时
   不能提交新的方法值。保留旧 `.next` 或忘记 `closed` 更新的模型变异均被检出。
   模型的报告回调不会抛出，`Reflect.apply` 由测试提供。生产恢复仍须验证原始接收者
   的调用能力、异常范围和退出目标，并保留真实可能抛出的处理器行为。
4. **是否由同一机制覆盖。** 构建显式控制前先复用原始 SSA、关闭保护范围和完成边。
   调用保留读到的函数和值接收者，所有恢复路径沿同一状态更新规则验证。临时诊断
   允许混合调用参与关闭边界发现，真实记录与两种优化级别的夹具都进入下一层关闭
   优先级验证。目标是区分未观察到关闭证据与经状态证明的关闭跳过，并为显式源码保留
   原始退出，不能把这种可观察的重入折叠成原生 `for…of`。真实方法在 PC 480 已有
   `closed` 为真时进入 PC 611 的跳过边。诊断记录了 PC 471 的 `Return` 进入、
   PC 501 的读取及 `kNotObserved`，源码层仍需验证各出口对应。

- `for_of_close_reentry_source_test` 和 `for_of_close_reentry_bytecode_test` 通过。
  扩展定向 CTest 通过 28/30，`for_of_user_try_member_draft_test` 和
  `for_of_user_try_member_variants_test` 在使用基线生产代码重建后仍在
  `for_of_iteration_test.cc:203` 失败。实际 `AlogUtil` 复导出仍是 `INCOMPLETE`，
  部分源码与前轮逐字节一致并通过语法检查，仅省略 PC 151 所在 `getFileName`。
  证据见 `1643-close-entry/explicit-reentry/` 下的 `ctest.log`、
  `current-actual/manifest.json`、`priority-actual.log`、`priority-O0.log`、
  `priority-O2.log`、`keep-next.log` 和 `forget-closed.log`。临时诊断未进入生产代码。

### 第 1,643 条的关闭跳过边与异常保留

1. **根因是否共用。** 关闭结果里的 `kNotObserved` 曾同时覆盖两条不同路径。第一条
   经过已关闭分支，读取和调用均未执行。第二条实际成功调用 `.return`，丢弃结果并
   继续传播进入关闭前的异常。后者在 `ports-O0.abc` 的 `first` 中能进入 PC 403
   的读取，调用 PC 419 后从 PC 430 原样抛出。完成端口必须为该路径保留调用。
2. **哪里还会触发。** 同一关系区分嵌套关闭、普通返回和异常转发。已有的关闭测试
   覆盖接收者、多个完成入口与结果检查。新反例替换跳过边为另一分支或非分支边，
   分别由独立关系校验和原始边输入校验拒绝。200、201、400、800 的既有定向
   回归与 O0/O2 的重入行为回归一并执行。
3. **哪些前提下可直接复用。** 已验证的关闭状态分析提供实际的布尔分支原始边。
   只有在本条路径未读取或调用前经过该边，才记录 `kGuardBypass`。调用成功后
   若未执行结果检查且退出仍传播同一 `Throw`，记录 `kUncheckedReturn`。延续
   相同的异常目标和值仍是独立义务。正常完成若确实经过已关闭边，需要显式续接。
4. **是否由同一机制覆盖。** 关闭入口推导提供原始边，关闭关系和反向校验按各自
   工作队列读取原始 SSA 与异常边。完成端口和构树校验消费同一分类。没有新增
   图遍历。`getFileName` 的临时诊断证实 PC 480→611 的跳过边，读、调用、对象
   检查与成功出口分别保留。优化版的下一处证明差异是预期返回值为入口值 28，
   PC 637 的实际退出返回合流值 36。公共身份分析将两者归于同一个入口值 28，
   关闭关系仅折叠复制，尚未复用这个稳定入口身份。独立 O2 夹具复现同样的
   差异，O0 两侧已经是同一个入口值。后续保留原始边和值，单独校验同一动态绑定。

- Release 构建通过。33 项定向 CTest 中 31 项通过，其余两项为前轮已复现的
  `for_of_user_try_member_{draft,variants}_test` 失败。按序复验前 1,679 条得到
  1,665 条完整、9 条仅结构、4 条拒绝、1 条部分恢复。所有清单逐项一致，完整与
  部分源码及其两类位置表逐字节相同。`AlogUtil` 仍只省略 `getFileName`，已导出
  的部分源码通过 `node --check`。可查 `guard-bypass-completions-1679-summary.json`
  和 `1643-close-entry/guard-bypass/` 下的 `ctest-completions.log`、
  `ports-diagnostic.log`、`raw-outcomes-actual.log` 与 `return-identity-actual.log`。

### 第 1,643 条的稳定入口返回值

1. **根因是否共用。** 优化版从循环合流返回方法入口值的副本。关闭入口已使用
   公共 SSA 身份，原始退出回放保留了合流自身的编号，完成比较因此漏掉这一身份。
   原始回放的 Before、Commit、Catch、退出边和逐边的值选择均保持完整。
2. **哪里还会触发。** 任意经过复制和多入边合流的返回值都可能有两套编号。固定
   夹具加上回边自复制可稳定复现。用另一入口值覆盖回边时，结果仍保留独立合流。
   该反例与 O0/O2 的关闭重入、原有 200/201/400/800 定向回归一起验证。
3. **哪些前提下可直接复用。** 进入和退出均为同一目标的 `Return`，且两个有效
   输入的公共身份都指向当前方法激活的一次入口语言值。会重执行的指令定义与
   跨轮改值保留原有关系。成功、缺失方法、已关闭跳过的真实出口 PC 637 在诊断
   版均验证保持返回值。独立 O2 夹具也得到三条保持路径。
4. **是否由同一机制覆盖。** 关闭结果先独立复验原始关系，再用方法已有的身份表
   统一已证相同的入口返回值。完成端口、区域覆盖和构树消费同一结果。每个出口只
   追加常数次查询。仅发生改写时重新排序去重，空间沿用原有出口表。当前仍需显式
   迭代表示原接收者和可变的被调值，并为正常完成走已关闭边提供无关闭续接。

- Release 构建通过。33 项定向测试通过 31 项，另两项是预先复现的基线失败。
  前 1,679 条为 1,665 条完整、9 条仅结构、4 条拒绝、1 条部分恢复，清单和已
  导出的源码、入口与方法位置表逐字节一致。`AlogUtil` 仍只省略 `getFileName`，
  部分源码通过语法检查。可查 `return-frame-identity-1679-summary.json` 与
  `1643-close-entry/return-frame-identity/` 下的 `red-test.log`、`ctest.log` 及
  `diagnostic-actual.log`、`diagnostic-O0.log`、`diagnostic-O2.log`。

### 第 1,643 条的可变迭代调用与原生准入

1. **根因是否共用。** 关闭重入会沿普通或异常合流把 `.return` 传到原取步调用。
   旧逻辑发现两种来源就退出关闭关系推导，丢失仍可验证的入口、结果和出口。新分析
   保留该调用的原始被调值、接收者和缓存 `.next` 的读取。发现这两种来源不代表
   枚举了所有可能的实际被调值。
2. **哪里还会触发。** SDK API 18 的 O0/O2 样例验证单个、两个、三个顺序迭代器。
   各迭代器保留独立的调用位置。嵌套 O0 探查验证两个混合调用，嵌套 O2 的回执与
   基线一致，先于本分析在 `CatchRegionError` 停止。篡改或删除被调值证明均被独立
   校验拒绝。96 组既有 SDK 指令回放与源码对照继续通过。
3. **哪些前提下可直接复用。** 两个可达来源归属同一迭代器，实际调用沿用该接收者，
   原始步进、耗尽、读取结果和关闭边界仍需通过各自验证。复制与合流统一传播来源，
   不同迭代器的来源合并只产生冲突。真实 `getFileName` 在 PC 151 通过原始关系
   的独立验证，保留 PC 480→611 的跳过与实际执行或抛错的出口。
4. **是否由同一机制覆盖。** 稳定和可变调用使用同一原始迭代边界与关闭关系。每个
   SSA 值及其用值沿单个方法工作队列处理常数次，按协议排序保留证明。源码归属和
   完成端口在发射原生循环前检查可变调用。普通控制拒绝的保护范围与已分析结果
   对应时，准备阶段复用这份拒绝。实际方法的 `close_solve` 从 3 次降为 1 次，
   常设测试也核对了 O0/O2 的求解次数。显式源码仍需保留原接收者、缓存改写、异常
   重入和已关闭跳过的不同退出。

- Release 构建通过。33 项定向测试通过 31 项，只有两项既有用户 try 成员测试
  在同一断言失败。前 1,679 条为 1,665 条完整、9 条仅结构、4 条拒绝、1 条部分
  恢复，清单、已导出源码与位置表逐字节一致。`AlogUtil` 仍以 `INCOMPLETE`
  导出，只省略 `getFileName`。证据见 `mixed-advance-final-1679-summary.json`
  与 `1643-close-entry/mixed-advance/` 下的 `actual-proof-large-index.log`、
  `actual-verified.log`、`verified-ctest.log`、`*-proof.log` 和 `red.log`。

## TDZ 初始化事实与读取归属（2026-11-22）

- 复核确认两处共性。局部初始化见证与父作用域捕获有公共表示，但单条支配
  写入证明无法直接表达多个分支共同完成初始化。真实带检查读取的求值规划
  仍可能在调用、字面量或闭包组合时丢失归属，第 703 条曾在求值校验、覆盖
  和树构建接连暴露同一个缺口。另有 `super()` 成功才激活接收者的情况，
  与词法绑定共享成功边更新原则，其初始状态和允许操作由各自语义定义。
- 后续按原序遇到相关问题时，在共同分析中证明绑定实例在读取点是否沿所有
  可达边完成初始化，并让求值、构树和验证消费同一条读取归属及其异常边。
  父作用域捕获以实际读取时机为准，异常前的写入与成功 Commit 分开。
  继续用单路径未初始化、提前调用闭包和循环新一轮环境区分真实 TDZ 与
  可消除的检查。这次复核基于现有代码和第 703 条、条件参数的验证记录。

## 条件参数前后的真实 TDZ 读取（2026-11-21）

- 分阶段求值在原位置证明含 TDZ 读取的独立参数子树。调用引用与条件选择的
  共同证明核对原始参数顺序、接收者、异常派发与 staging 后才发布。多个条件
  参数之间也可放入这种子树。若选择值通过透明复制传递，末段证明仍按原汇合点
  确认该参数完成。
- 旧版的七条拒绝现均完整恢复，包括 BiologyLogAgent、FaceLogAgent、
  VerifyIdentityLogAgent、MFJsonAnalysis、SecurityCacheServiceImpl、ExifUtils
  和 TaskManager。透明传递的验证同时恢复了 CalendarBridgeExtension，
  TFToCardConfirmCubeVM 的首个拒绝推进到方法 14321283 的 PC 319。
- big.abc 的 430 条定向记录由 203 份完整增至 211 份。原 203 份完整源码与
  位置表逐字节一致，115 份 mjs 通过语法检查。四种实编译配置通过 3,072 个
  Node 差分场景，交换参数顺序或移除接收者的三个输出变体均被检出。固定编译
  回归 48/48，相关原生测试 6/6（含超时导出）。证据位于
  `build/review/codex-array-continuation/` 的 `checked-earlier-final-430-comparison.json`、
  `fixed-checked-earlier-final.log` 和 `checked-earlier-final-native.log`。

## 条件参数之后的真实 TDZ 读取（2026-11-21，上一轮基线）

- 分阶段调用允许暂存已经证明的后置参数，前面的条件参数用同一操作数的实际
  汇合点关闭成员引用和作用域。仅在两段证明同时成立时发布，最终验证重建边界，
  并保留捕获读取、TDZ 检查、接收者和异常派发。已经闭合的独立调用保留既有路径。
- default、O0、API 12 default、API 12 O0 四种实编译配置均从此前的拒绝恢复。
  Node 差分共 1,560 个场景，覆盖初始化前的 `ReferenceError`、条件回退、初始化后的
  getter 及原始接收者。固定编译回归 48/48，相关原生验证 6/6，其中包含
  `method_timeout_export_test`。
- big.abc 的 381 条和独立的 46 条定向记录分别保持 173/381 和 27/46 完整。
  200 份完整源码和位置产物逐字节一致，109 份 mjs 通过语法检查，其余诊断一致。
  BiologyLogAgent、FaceLogAgent 和 VerifyIdentityLogAgent 的 TDZ 读取位于
  所选条件参数之前，仍缺前缀组合证明。证据位于
  `build/review/codex-array-continuation/` 的 `checked-argument-join-381-comparison.json`、
  `checked-argument-join-46-comparison.json` 和 `fixed-checked-argument-join.log`。

## 后续调用参数中的模块和捕获读取（2026-11-21）

- 分阶段表达式的所有者索引保留进入最终根的原始操作数使用位置。
  后续参数检查沿已验证的模块读取和 guard 归属核对原始参数顺序，
  包括位于其他表达式内部的调用。已证明初始化的捕获 guard 可以
  跨过，真实 TDZ 检查、异常 staging、原始接收者和求值顺序仍受核对。
  最终根的所有权按操作线性建表，单次查询为 O(1)。嵌套消费者
  复用原有操作数祖先检查。未引入样例、PC、寄存器或参数数量条件。
- big.abc 同批 381 条定向记录，完整数由 159 增至 173。新增
  GeocodeBridgeExtension（7007913）、FollowCommonVM（7352235）
  等 14 条。原 158 份源码及位置表逐字节一致。GoodsFeedsTabListVModel
  的 `onLoadMore` 只改变 8 个临时名称，按一一替换核对文本一致，
  位置表逐字节一致。90 份完整 mjs 通过语法检查。
- 另选 46 条未重叠的历史表达式归属拒绝作补充回归，基线与当前
  均为 27 条完整，源码、位置表及其余诊断一致，19 份 mjs 通过
  语法检查。对照见 `checked-suffix-holdout-final-46-comparison.json`。
- CdpUepTraceEventManager（5236044）越过方法 5237332 的 PC496，
  目前停在同一方法 PC705 的后续参数组合。BiologyLogAgent 的
  PC345 仍需要把真正可能抛出 TDZ 的捕获读取接入调用前缀。
  对后置捕获读取的实编译探针已确认组合器能证明局部后缀，
  尚不能在同一事务中闭合更早的选择参数与方法引用。
- `checked_call_suffix` 的默认、O0、API12 默认和 API12 O0
  均由引用拒绝变为完整输出，各通过 288 项 Node 对照。
  覆盖模块属性、调用、构造、捕获属性、原接收者以及异常顺序。
  对照检测到方法晚读、内层接收者丢失及误把 nullish 当作 falsy。
- 固定编译回归 48/48（73.670 秒），原生定向回归 4/5。
  超时导出测试通过，`guarded_reference_arms_test` 仍在基线
  已知的第 249 行工作量断言失败。证据位于
  `build/review/codex-array-continuation/`，含
  `checked-suffix-release-381-comparison.json`、
  `checked-suffix-native.log`、`fixed-checked-call-suffix.log`
  及 `checked-composition-cell-right.log`。

## 循环清理转发的受检查读取（2026-11-21）

- 透明清理处理器转发异常时，复用原始动作区域已核对的原生读取。
  同一个受检查的读取可以覆盖读取和 guard 的原始异常，仍逐条核对
  转发目标和 finally 状态。内部 VM 阶段不产生额外的源码动作或
  原生成功值。每条异常只作常数次查询，无额外扫描或样例条件。
- CategoryResultFeedViewModel（6485361）生成完整源码。原报告
  把位置标在方法 6486772 的首个循环取得迭代器 PC114，实际拒绝来自
  PC482 的惰性模块读取。重建已证明其原生读取，转发核对原先只查
  直接操作和枚举动作。单条证据见 `category-forwarding-ports.log`
  和 `category-guarded-forward-comparison.json`。
- `forwarded_module_iteration` 的默认、O0、API12 默认和 API12 O0
  均从循环恢复拒绝变为完整输出，各通过 72 项 Node 行为对照。
  检查嵌套迭代器关闭、异常身份、模块活绑定和跨迭代捕获。
  对照检测到缓存导入绑定、吞掉转发异常和跨迭代重用捕获绑定三种变异。
- big.abc 的 381 条 Release 定向记录由 120 条完整增至 159 条。
  原 319 条中新增 1 条，补充的 62 条中新增 38 条。原 120 份
  完整源码及位置表逐字节一致，83 份完整 mjs 通过语法检查。
  本轮两次修复合并计数为 118 增至 159。
- 三条记录的个别方法协作超时并发布了 `INCOMPLETE`。RichTextRenderer
  的方法 4094543 在 2007 ms 停止，AIXU2IFeature 的方法 9737208
  在 2205 ms 停止，SocialBCMemberProcessor 的方法 14041292
  在 2193 ms 停止。前两份 mjs 通过语法检查，批次继续到结束。
  对照在 `build/review/codex-array-continuation/`，含
  `guarded-forwarding-release-381-comparison.json` 和
  `short-circuit-and-forwarding-381-summary.json`。
- 最终固定编译回归 47/47（72.239 秒），原生定向回归 8/9。
  超时导出测试通过，`guarded_reference_arms_test` 仍在与本轮
  基线相同的精确工作量断言失败。见
  `fixed-guarded-forwarding-final.log` 和
  `guarded-forwarding-all-native.log`。

## 连续短路参数中的保留值（2026-11-21）

- 分阶段调用沿只有单一后继观察者的纯 SSA 复制链识别原始 phi
  输入。条件测试对保存值的写入必须先于转发复制，独立计划验证重新
  建立该证明。原输入、参数左到右顺序、调用接收者及异常出口保留
  原有核对。未用样例名、PC、寄存器或固定复制数放行。
- big.abc 同批 319 条定向记录，完整数从 113 增至 115。新增
  NFCLandingPreFetchService（12507150）及 Base64（9947135）。
  原 112 份完整源码和位置表逐字节一致，62 份完整 mjs 通过语法
  检查。CMControl（5132269）把临时量的初始化移到同一条件内，
  位置表逐字节一致，提取前后条件通过 121 组 Node 对照。
  另选 62 条未重叠的历史调用和迭代恢复拒绝，基线与当前均为
  5 条完整，均逐字节一致，3 份 mjs 通过语法检查。
- CategoryResultFeedViewModel（6485361）越过方法 6485699 的
  PC261，单条和批次均推进到方法 6486772。最终恢复见上方记录。
- `phased_short_circuit_arguments` 的默认及 API12 默认各通过
  396 项 Node 行为对照。覆盖连续 `||`、`&&`、`??` 参数，
  getter 次数、方法读取先后、接收者、异常及更早计算的回退值。
  对照能识别参数提早读取、混淆 nullish 与 falsy 及重复 getter。
  两种 O0 的保留复制先于测试，仍分别在 PC124 和 PC120 拒绝。
- 固定编译回归 46/46（73.030 秒）。原生定向回归 4/5，
  `guarded_reference_arms_test` 在 edb0ef83 基线及当前均于第
  249 行的精确工作量断言失败。超时导出测试通过。证据位于
  `build/review/codex-array-continuation/`，包含
  `short-circuit-dominance-release-319-comparison.json`、
  `short-circuit-heldout-final-62-comparison.json`、
  `fixed-short-circuit-copy.log` 和 `short-circuit-dominance-native.log`。

## 保留调用参数的先前求值（2026-11-21）

- 条件分析按共享效果前驱分开已物化的值和连续求值后缀。
  对方法调用先证明被保留值在读取方法属性前已经提交且可用，再让
  条件表达式读取该值。只有后缀进入参数的求值区间，独立重建的调用
  验证仍核对原方法接收者、效果顺序和异常状态。每个被保留的根只
  核对一次，无额外图扫描、样例条件或重试。
- `retained_conditional_prefix` 的默认、O0、API12 默认及 API12 O0
  从引用拒绝变为完整输出，各通过 72 项 Node 行为对照。验证覆盖
  保留值的早期计算、条件取值、方法属性读取、转换及 catch 局部量。
  对照检测到方法晚读、丢失 catch 保存值和把 nullish 判断缩为 null
  三种变异。
- 加入调用起点的可用性证明后，同批 319 条 Release 定向记录的完整
  数由 110 增至 113。新增 FaceBlobManagerPb（11207227）、
  ExternalCardManager（4997053）和 HCSwitchAnimManager（6661068）。
  原 110 份完整源码和位置表逐字节一致，60 份 mjs 通过语法检查。
  未加调用起点证明的试验版曾使 GoodsFeedsTabListVModel 和
  PocketListVModelV2 拒绝，并改动 DisplayAnimationView 源码。
- NFCLandingPreFetchService 的首次拒绝从方法 12507920 的 PC335
  推进到方法 12508007 的 PC832。最终批次 AIXU2IFeature 的类成员
  9737208 在 2069 ms 停止，保留的 `INCOMPLETE` 源码通过语法检查，
  清单继续生成后续 116 条记录。
- 固定编译回归 45/45（73.830 秒），原生定向回归 7/7。两次修复合并
  使同批 319 条完整数从 106 增至 113。证据位于
  `build/review/codex-array-continuation/`，包含
  `retained-start-release-319-comparison.json`、
  `for-of-and-retained-start-release-319-summary.json`、
  `fixed-retained-start-final.log` 和 `retained-start-native.log`。

## 循环内的条件调用参数（2026-11-21）

- 分阶段条件与调用前缀复用 `for…of` 已验证的私有传递归属。
  只有带 `kTransport` 所有权且可安全省略的原操作可以跨过。
  原调用接收者、求值次序、分支边及异常 staging 检查均保留。
  构树和独立流验证把惰性分支内的私有传递映射到原生循环。
  新增判断为逐操作常数查询，无样例、PC、寄存器或布局条件。
- big.abc 同批 319 条 Release 定向记录，完整数从 106 增至 110。
  新增 CMControl（5132269）、CDPBService（5234191）、
  CaptureForIndustryExtension（8429100）和 MetadataRemoteController
  （9643034）。原 106 份完整源码和位置表逐字节一致，59 份
  mjs 通过语法检查。
- FaceBlobManagerPb（11207227）在 8f71ad16 单独复跑三次均先停在
  方法 11207656 的 PC1865。当前单条及同批定向运行均越过该方法，
  当时停在方法 11207917 的 PC750。条件前缀还列入同一分支更早
  已计算的值。该值与末尾加法之间隔着可观察操作，异常状态也不同，
  后续验证见上方先前求值记录。
- 同批 AIXU2IFeature（9736694）的类成员 9737208 在 2025 ms
  协作超时，产物保留同一 record 的其余可验证源码，并以
  `INCOMPLETE` 标记缺口。该 mjs 已通过语法检查。
- `for_of_conditional_arguments` 的默认、O0、API12 默认和 API12 O0
  均完整输出，各通过 312 项 Node 行为对照，覆盖嵌套迭代、属性取值、
  分支选择、接收者、隐式关闭及用户 catch。两种默认编译此前拒绝，
  两种 O0 原本完整。行为对照检测到方法晚读、交换条件分支和错误
  catch 返回值三种变异。循环体修改局部量且外层 catch 跨异常出口
  读取它的探针仍拒绝，现已推进至独立表达式清点。
- 固定编译回归 44/44（73.783 秒），原生定向回归 6/6，包括单方法
  超时。证据位于 `build/review/codex-array-continuation/`，包含
  `for-of-conditional-release-319-comparison.json`、
  `face-transport-decision-comparison.json`、`face-actual-scope-trace.log`、
  `fixed-for-of-conditional.log` 和 `for-of-conditional-native.log`。

## 条件数组展开作为调用参数（2026-11-21）

- 普通和异常控制流都复用已验证的数组构造计划，把展开、私有游标和
  嵌套求值放回所属分支。条件分支的实际观察范围保留展开后的属性读取，
  游标纯值只在没有源码观察者时省略。直接字面量分支以实际可抛出操作
  核对 catch 状态。事件归属、原始操作数和异常次序分别由独立验证重建。
  新增扫描按操作和 SSA 使用边线性计费，未添加样例或固定布局条件。
- big.abc 同批 100 条定向记录的完整产物由 54 增至 55。
  GoodsFeedsTabListVModel（10778559）越过方法 10779460 的 PC371，
  完整源码通过语法检查。原 54 份源码与位置表逐字节一致。
- 按历史相同调用引用诊断选出的另外 219 条记录，用 b5077ccf 和本次
  Release 分别实测。完整产物由 49 增至 51，新增 StockCubeManager
  （6908494）和 STPermissionUtil（13069522）。原 49 份源码和位置表
  逐字节一致。FaceBlobManagerPb（11207227）在该批报告方法
  11207917 的 PC750。后续单条复跑仍先停在方法 11207656 的 PC1865，
  稳定推进见上方循环记录。两批共 59 份完整 mjs 通过语法检查。
- 实编译样例 `phased_spread_arguments` 覆盖有无 catch、直接数组、
  命名属性和普通流的索引读取。默认及 API12 默认各通过 400 项原始和
  生成源码的 Node 行为检查，覆盖方法读取、接收者、条件短路、迭代和
  异常传播。行为检查能发现过早展开和错误属性接收者。两种 O0 仍有
  条件调用引用拒绝。异常流中的常量索引读取和将新数组 length 读作
  源码值的构造证明仍欠覆盖。
- 固定编译回归 43/43（67.019 秒）。原生定向回归通过 8/9，
  包含 `method_timeout_export_test`。另一个 `literal_arm_view_test`
  在 b5077ccf 基线和当前版本均于第 926 行的求值计划断言失败。
  证据位于 `build/review/codex-array-continuation/`，含
  `spread-closure-release-100-comparison.json`、
  `spread-neighbor-release-219-comparison.json`、`spread-conditions-native.log`
  和 `fixed-spread-conditions-final.log`。

## 嵌套调用的求值前缀（2026-11-21）

- 分阶段选择可以消费已检查的内层调用。沿原始方法属性读取与调用
  Commit 对齐区间，检查内层结果在外层选择前就绪，并保留接收者、
  catch 分发和前缀值的使用范围。按支配顺序检查独立调用组，按实际
  依赖传播作用域失败，内层调用仍可独立恢复。无固定嵌套深度。
- GoodsFeedsTabListVModel（10778559）越过方法 10779489 的
  PC493，当时停在方法 10779460 的 PC371。这次诊断为保留的方法引用，
  尚无已识别的选择参数前缀证据。同批 88 条 Release 定向记录中，
  50 份完整源码和位置表通过逐字节对比，27 份 mjs 通过语法检查。
- 从历史调用前缀诊断选出额外 12 条，用 e88dd3e7 与本次 Release
  重新测量。完整输出由 2 增至 4，新增 DetailAssociationViewModel
  （7123658）和 UpdateTraceHelper（10486366）。原 2 份完整源码及
  位置表通过逐字节对比，2 份 mjs 通过语法检查。WidgetFollowVM
  的首次拒绝仍为 PC375，调用诊断已推进到作用域核对。
- 实编译样例 `phased_nested_call_prefix` 覆盖单层嵌套、并列参数
  及三层嵌套。默认、O0、API12 默认和 API12 O0 均由基线拒绝变为
  完整输出，各通过 188 项原始与生成源码的 Node 行为检查。之前
  `phased_sibling_arguments` 的两种 O0 仍有尚未归属的条件分支。
- 行为检查能发现内外方法属性晚读和内层接收者丢失三种变异。
  原生定向回归 6/6，固定编译回归 42/42（65.354 秒）。
  证据位于 `build/review/codex-array-continuation/`，包含
  `prefix-closure-release-88-comparison.json`、`prefix-goods-probed.log`、
  `prefix-extra-current-comparison.json`、
  `prefix-goods-next-insns.jsonl`、`native-prefix-calls-final.log` 和
  `fixed-prefix-calls-final.log`。

## 跨分支的复合参数（2026-11-21）

- 先验证后续参数的实际求值区间，再以原始 join 和参数使用位置接回
  前面的可选链。选择验证负责前缀和方法引用。组合验证从原图重建
  后续参数区间，核对单次消费、原始顺序和异常状态。已经内联的参数
  也可提供区间证据。
- 线性字面量沿既有 LiteralPlan 的所有者索引嵌套定义与操作数。
  组合从最后一个定义回查分配，要求完整消费原始事件，且途中无
  外部事件、拷贝或汇合，所有可抛出点保留同一 catch 状态。新增
  索引按操作和使用边扫描，未使用样例名、寄存器或固定参数数放行。
- big.abc 同批 88 条 Release 定向记录，完整输出由 48 增至 50。
  新增 PocketListVModelV2（10783994）和 SocialChatMsgStoreManager
  （13849417）。原 48 份源码和位置表逐字节一致，27 份 mjs 通过
  语法检查。GoodsFeedsTabListVModel（10778559）已越过方法
  10780040 的 PC776 和 PC963，当时停在方法 10779489 的 PC493。
- 固定实编译样例 `phased_sibling_arguments` 覆盖带条件的构造参数和
  线性嵌套字面量。default 与 API12 default 各通过 144 项原始与
  生成源码的 Node 行为检查。行为检查能识别方法读取推迟、构造函数
  读取推迟和接收者丢失三种变异。两种 O0 保留 PC151 的前缀拒绝，
  与修复前结果一致。
- Release 原生定向回归 6/6，固定编译回归 41/41（65.138 秒）。
  定向证据位于 `build/review/codex-array-continuation/`，包含
  `sibling-checked-release-88-comparison.json`、
  `sibling-next-goods-insns.jsonl`、`fixed-sibling-arguments-final.log`
  和 `native-sibling-arguments-final.log`。

## 复合参数中的方法调用（2026-11-21）

- 分阶段求值沿唯一真实消费把已验证的暂存字面量接入参数树。验证重建
  每项原始事件的归属，再检查整棵参数树的左右求值顺序与异常状态。
  构造函数取自模块绑定时，共同顺序检查同时消费原始读取和 guard，
  保留读取时的构造函数身份。这一路径用于修复仍待恢复的调用引用。
- 定向运行原 64 条记录和额外抽样的 24 条同类历史拒绝，完整输出由
  44 条增至 48 条。原 44 份源码和位置表逐字节一致，26 份 mjs
  通过 `node --check`。新增 DetailLoadDataViewModel、HUtil、
  AuthCenter 和 CreateToAccountVM。
- 原生定向回归 6/6，固定编译回归 40/40。新增
  `phased_compound_call` 的 default 与 API12 default 各通过 180 项
  原始和生成源码的 Node 行为对照。对照能检测三种错误，分别是方法
  属性晚读、接收者丢失和过早读取模块构造函数。两种 O0 在 PC37
  保留暂存索引字面量的有类型拒绝。
- StockOneVideoPage 推进到方法 13017779 的求值内存额度，
  `stock-method-budget.json` 显示未到打印阶段。GoodsFeedsTabListVModel
  与 PocketListVModelV2 当时的调用拒绝由 `sibling-call.js` 复现，
  后续进展见上方跨分支复合参数记录。
- 证据在 `build/review/codex-array-continuation/`，含
  `compound-module-targeted-comparison.json`、`fixed-compound-module.log`
  和 `native-compound-module.log`。全量 big.abc、整语料、全量 RSS
  与 Ark 设备验收仍暂停。

## 异常流数组中的嵌套字面量（2026-11-21）

- 在分阶段求值计划中，按子字面量的唯一实际消费定位父属性的 RHS，
  使用共同 SSA 可用性和效果顺序证明子构造的完整区间。自底向上合并
  子区间与 catch 分发及快照，并从原始图中重建证据来核对发布位置。
  仍以字面量语法生成索引自有属性，保留继承 setter、getter 和异常的
  原始语义。依赖归并使用按操作索引和工作队列，额外扫描与空间分别为
  O(操作数 + SSA 使用边数) 和 O(操作数)，纳入求值预算。
- 原有谓词计划优先。暂存索引字面量缺少投影时，以剩余工作量重试一次
  扩展的选择前缀。前缀仅合并已有词法初始化证明的 guard，并保留原
  异常及 cell 检查。新增恢复条件依赖原始使用、区间和异常义务，
  无样例、寄存器、PC、同块或固定选择数条件。
- 定向复跑 big.abc 的 64 条记录，完整源码由 30 条增至 42 条。
  原 30 份源码、入口位置表和方法位置表逐字节一致，23 份 mjs 通过
  `node --check`。Network（4421034，109 个方法）现已完整输出，
  模拟宿主模块下对 `unifyLogin` 的 28 项 Node 检查通过。Decorators
  （4372490）仍完整输出同一份 `.ets`。
- 原生定向回归 6/6，固定编译回归 39/39。新增
  `phased_array_elements` 的 default 与 API12 default 各完成原始与
  生成源码共 220 项 Node 行为观察，覆盖
  读取顺序、原异常、数组身份和自有属性描述符。两种 O0 仍在 PC15
  保留有类型的投影拒绝，待统一证明跨两次纯复制和保留存储的选择值。
- 其余 22 条中，13 条仍拒绝暂存索引字面量，7 条拒绝调用引用，
  2 条拒绝其他语义或控制流检查。GiftGroupComboVM（10732276）和
  GiftComboVM（10734398）都停在 PC96 的数组分配。两者的元素
  包含空值选择、取负和带词法捕获的函数，见 `gift-group-insns.jsonl`
  与 `gift-single-insns.jsonl`。
- 7 处调用拒绝均保留了方法属性读取，尚缺读取与调用之间的共同顺序
  证明。5 处的参数由构造调用产生，2 处由含数组的对象字面量产生。
  `constructor-call.js` 和 `object-call.js` 的 DevEco 实编译探针均
  复现调用引用拒绝。原始源码上的 Node 对照确认方法 getter 在参数前
  读取，调用接收者保持原对象，参数抛出时跳过调用并保留原异常对象。
- 证据在 `build/review/codex-array-continuation/`，含
  `phase-lexical-proof-comparison.json`、`fixed-phase-lexical-proof.log`、
  `native-phase-lexical-proof.log`、`network-runtime-final.log`。
  全量 big.abc、整语料、全量 RSS 与 Ark 设备验收仍暂停。

## 正常流数组与外层对象的构造边界（2026-11-14）

- 收集嵌套短路选择的完整 SSA 读边，记录拥有选择的暂存索引数组。
  求值验证重建谓词、保留边、支配关系、唯一消费和完整的原始效果区间。
  字面量分组沿正常单入口路径和可消费的完整选择建立候选关系，
  允许内层数组在外层对象原有字段写入处完成。当外层字面量跨过候选
  区间之外的控制流时，仍可保留外层语句。候选关系用路径压缩线性构建；
  原字段、索引提交表和语法所有权分别核对。
- DevEco 实编译对照覆盖 direct、嵌套对象元素、普通属性写入和跨分支的
  外层字面量四种消费。default、O0、API12、API12-O0 均完整输出，
  每种 354 项 Node 观察核对 getter 顺序、抛出的原对象、短路、数组
  刷新身份、继承 setter 和自有索引描述符。原生定向 3/3，固定编译
  套件 38/38。29 条 big.abc 定向记录仍为 28 完整、1 拒绝，
  原 28 份源码及位置表逐字节一致，17 份 mjs 通过 `node --check`。
- Network（4421034）的 `unifyRegisterAll`（4422919）已通过 PC663。
  当前拒绝移至 `unifyLogin`（4422131）PC767 的另一处暂存数组。
  `try-out-direct` 和 `try-out-nested` 实编译探针复现同一拒绝：
  带异常边的构造中，含选择的元素对象未归入数组写入的效果区间。
  现有异常流先构建各自字段的计划，数组层尚缺经过各子对象、选择和
  缓存异常状态的完整效果证明。
- 证据在 `build/review/codex-array-continuation/`，含
  `domain-comparison.json`、`fixed-domain.log`、`native-domain.log`、
  `network-proof.log`、`network-next-insns.json` 和 `try-owners.log`。
  全量 big/语料/RSS 与 Ark 设备验收仍暂停。

## 对象字面量方法继承本地模块槽位（2026-11-14）

- 正常流在对象缓冲字面量的分配点保留创建时的模块槽位集合。创建索引、
  绑定和正常/异常流子方法验证核对同一个原始字面量池槽、创建者和 PC，
  通过属性序号区分同一分配产生的不同方法。调用仍读取实时绑定。
- 四种实际编译配置 default、O0、API12、API12-O0 均由基线拒绝变为
  完整输出。每种对原始和生成源码共执行 108 项 Node 检查，包含方法
  身份、同步/异步、重绑后的值、接收者和原异常。原生测试覆盖分支
  漏写、分配后才写、同 PC 错误缓冲槽，及现有 staged indexed array。
- 同一批次 29 条定向记录仍为 28 完整、1 拒绝，且 28 份源码及位置表
  逐字节一致，17 份 mjs 通过 `node --check`。Decorators（4372490）
  仍为完整 `.ets`，元数据包含 45 个方法。Network（4421034）已通过
  `onSuccess`（4422701）PC366，推进到 `unifyRegisterAll`（4422919）
  PC663 的数组分配。现有求值计划未取得从 PC699 开始的索引定义的完整
  字面量归属。用四元素实编译复例可复现 default 拒绝、O0 完整的差异。
  尝试只从首个字段开始遍历仍无法跨过较早的空值合并，且破坏既有数组
  回归，已撤销该试验。下一步应把前缀选择的 SSA/效果归属和字面量消费
  用同一份完整证据连接起来。
- 证据在 `build/review/codex-buffer-module/`，含 `comparison.json`、
  `native-final.log`、`native-binding.log`、`fixture-default.pa` 和
  `array-debug4.log`。固定可执行文件重跑编译回归 37/37（204.644s），见
  `fixed-stable.log`。全量 big/语料/RSS 与 Ark 设备验收仍暂停。

## 复用本地导出槽位索引（2026-11-14）

- `ModuleExports` 保留已校验的导出名、wire row 顺序及槽位，并复用重复名
  检查时的排序索引查询默认导出。记录打印使用相同的槽位和名称，逐行核对
  源码局部命名表，省去第二次导出名解码和复制。查询 O(log E)，额外保留的
  E 项下标已计入原导出预算。
- 13 项原生和模块集成测试、36 项固定编译回归通过。29 条定向记录中
  28 完整、1 拒绝，17 份 mjs 通过 `node --check`。原 28 条 manifest
  项及已发布源码和位置表一致；加入定向集合的 ConfigUtils 已能完整输出，
  与变更前的单条基线相同。证据在 `build/review/codex-module-exports/`。
- 原先对 Network PC364 的导入定位已由固定 ISA 表纠正。Opcode 125 是
  `ldlocalmodulevar`，此处读取 Network local slot 6 `getExtParamsByKey`。
  模块入口 4422047 PC81 写入该槽，onSuccess 4422701 由方法 4422919
  PC1602 的对象字面量创建。剩余修复围绕同一模块的创建时槽位状态。

## WindowSizeClass 完整输出（2026-11-14）

- 定向 big.abc **27 完整 / 1 拒绝**。新增 WindowSizeClass（4388169），
  既有 26 份结果逐字节一致，16 份 mjs 均通过 `node --check`。
  Network（4421034）仍缺 method 4422701 PC366 的模块槽位证明，
  PC364 的正确槽位空间见上节。
- 共同 selection 发现区分候选和已提交的求值所有者。短路表达式发布时，
  只有计划已拥有的子 selection 才能进入外层求值树。其他分支保留原有
  控制流，由共同 operand、flow 和效果核对验证。此前错误的提升会把
  getter 和嵌套可选链留在语法树之外。
- 配对 `optional_comparison` 的 default、O0、API12、API12-O0 都从
  旧 CLI 的孤立表达式拒绝变为完整输出。每种配置通过 3,300 项 Node
  观察和两项行为变异对照，检查短路、重复 getter、null/undefined 和
  原异常对象。对实际 WindowSizeClass 源码在模拟宿主模块下加载，比较
  `changed` 的 3,675 项行为，检查两个静态回调及其热更钩子分支。
- 固定编译套件 36/36（63.224s），相关 selection CTest 3/3。证据目录
  `build/review/codex-initializer-family/` 内有 `selection-comparison.json`、
  `selection-fixed-final.log`、`selection-native.log` 和 `window-runtime.log`。
  全量 big/语料/RSS 仍暂停，尚无 Ark 或设备验收。

## 静态初始化器闭包与类名读取（2026-11-14）

- 静态初始化器按真实函数族保留语法所有者。根节点沿用类初始化端口、原图
  和 native static 字段/块语法，子函数统一验证捕获、ABI、原始写入及义务。
  跨静态字段和块的局部绑定由实际打印作用域检查。子函数的源码位置进入
  类打印内部映射，记录导出器的 descendant method map 仍是部分覆盖。
- `copies`、`throwing` 和新增 `initializer_nested` 完整输出。后者实际执行
  两层箭头函数，对照类名与外层参数捕获。类成员中 `void C` 丢弃读取也恢复，
  仅接受已有 cell/逃逸数据流证明的消除，核对原读取和 guard 的两个锚点。
  类源码集成共 11 个完整样例、44 项 Node 执行对照，`outer_tdz` 仍拒绝。
- 定向 big.abc 28 条仍为 **26 完整 / 2 拒绝**。既有 26 份完整源码逐字节
  一致，15 份 mjs 通过 Node --check。WindowSizeClass 已通过 4388742
  `kInitializerFamily`，后续方法 4388495 PC230 的成员读取仍未连到最终
  AST。最小实编译复例为 `return a.x !== b.x || a.y?.z !== b.y?.z`，
  default 和 O0 均复现。跟踪显示主 selection 已登记两条 scoped
  `arm_prefixes`，这些前缀的表达式没有被实际选中树消费。应在共同
  selection 计划中核对惰性位置、可用性、getter 次序和异常边。
  Network（4421034）仍在 4422701 PC366，待本模块槽位证明。
- 构建通过，固定编译套件 36/36（68.878s），相关 CTest 22/23。
  `nested_members_800` 在族 enclosure 达内存额度，
  冻结旧 CLI 对同一 ABC 也报 `FamilyEnclosureError:kResourceLimit`。
  新增 200/201/400/800 字段闭包探针，前三项完整并通过 Node，800 项
  返回打印资源失败。全量 big/语料/RSS 仍暂停。
- 证据目录 `build/review/codex-initializer-family/`，包含
  `verified-comparison.json`、`ctest-verified.log`、`fixed-verified.log`、
  `scaling/summary.json`、`scale-baseline/manifest.json`、
  `member-throwing-anchors.log` 和 `window-orphan-tree.log`。

## 静态字段接收者与初始化器所有者（2026-11-14）

- WindowSizeClass（4388169）的 initializer 4388742 已通过 PC15 处的
  `LiteralError:kReceiver`。正常流使用完成存储证据、SSA copy/phi 别名、
  每槽单次写入计数和闭包暴露可达性证明字段接收者是原 ABI `this`。
  读取消除只适用于非抛出的原始词法读取。证明覆盖分块和回边，保留实际
  字段定义、RHS 求值和存储效果。规划和独立校验共用同一身份规则。
- 类初始化器重绑定源码所有者时同步更新 `ThisExpr` 和 `NewTargetExpr`。
  调试捕获确认重绑定前后漏掉后者曾触发 `TreeStructureError:kUnsupportedSyntax`。
  当前实际拒绝到 initializer 4388742 PC168，`kInitializerFamily`，即字段
  RHS 创建闭包，尚欠初始化器及其子函数的完整捕获、语法所有者和打印接入。
  继续从这个边界处理，不能把子函数省略或只改诊断门槛。
- Network（4421034）PC366 的混合值来自 PC364。后续按固定 ISA 表复核为
  Network local slot 6 `getExtParamsByKey`。曾把它与 import slot 6
  `ConfigUtils` 对应的依赖图结果混用，此结论已更正。
- `cell_plan_test` 和 `class_accessor_tree_test` 通过。原生覆盖 200/201/400/800、
  CFG 拆分、复制、再写与闭包暴露反例、伪造别名拒绝、精确及少一预算。
  实际生成源码新增 270 项 Node 字段语义对照，覆盖三种 ISA profile、
  creator 控制流变化、字段块拆分和逆物理布局。固定编译 36/36（76.786s）。
  `class_initializer_file_test` 在 Immersive 固定例的第 395 行失败，
  用 c6e3d116 的受影响编译单元重链接后复现同一断言。
- big.abc 定向集合仍为 **26 完整 / 2 拒绝**。26 份完整源码逐字节一致，
  15 份 JavaScript 经 Node --check。全量 big/语料/RSS 仍暂停。
  证据在 `build/review/codex-receiver-provenance/`，包括 `comparison.json`、
  `syntax-throw.log`、`window-second/manifest.json`、`runtime-final.log`、
  `ctest-passed.log`、`fixed-final.log`、`baseline/immersive.log` 和
  `network-module-evidence.json`。总目标继续推进。

## WakeSchemeInterceptor 完整输出与正常完成路径证明（2026-11-14）

- WakeSchemeInterceptor（4412411）现完整输出。28 条定向记录为
  **26 完整 / 2 拒绝**，原有 25 份源码逐字节不变，15 份 mjs 通过
  Node --check。WindowSizeClass、Network 的外层失败报告与基线一致。
  WindowSizeClass 的外层 ClassSelfError 与此前调试定位到的 initializer
  LiteralError 是不同层级的证据，不能据报告位置差异认定回退。
- Wake 方法 4414064 PC195 的成员引用失败是后续控制流降级的连带结果：
  共享分支存在提前 return，原检查要求所有路径仍经过 lexical stop，
  导致整个方法使用 forward regions，较早的可选实参失去 selection 恢复。
  不改成员调用检查，改为分别证明到达 follow 与正常完成路径的归属。
- 保留原 all-path 后支配树，新增按正常/未知出口可达性索引的 DAG 后支配树；
  return/throw-only 后继不参与正常完成的 LCA。共同所有权、原始边、
  独立 verifier 均保留。开放 decision 同时检查 shared 与 fallback。
  正常出口 follow 补全仅在原有两个布局提案发生所有权冲突后尝试，
  已成功布局不受影响；不重试失败 verifier，不复制/删除原块。
- 新增 abrupt_decision_call，default/O0/API12/API12-O0 全部完整输出；
  冻结 6687c873 CLI 四配置均 CallReferenceError:kNotInline。
  每配置 864 项 Node 观察和 3 个源码变异，覆盖 getter 顺序、实参、this、
  提前返回和逐观察点异常。原生覆盖 2/200/201/400/800、反向边、拆分边、
  abrupt/正常 follow、伪造正常旁路、精确及少一内存/工作预算与几何增长。
- 重建后的控制流 CTest **4/4（2.53s）**；固定编译套件 **36/36（62.192s）**。
  全量 big/语料/RSS 继续暂停；这些结果不是整应用运行或全量完成证明。
  本轮证据 build/review/codex-wake-reference/：control-probe.log、before.json、
  build-ordered.log、ctest-ordered.log、fixed-ordered.log、accepted-batch/manifest.json、
  comparison-accepted.json。总目标仍进行中，下一项为 WindowSizeClass 的
  initializer receiver/captured-cell 证明，再处理 Network 的 internal-value 拒绝。

## 正常 try 出口与提前返回的分支布局（2026-11-14）

- WakeSchemeInterceptor 原失败并非异常区域入口发现失败：实际由
  ControlCheck::Run 在普通 try-exit port（813）仍带 lexical stop（296）时拒绝。
  控制流布局将共享正常出口错误地置于 fallback 前，独立校验正确阻止了输出。
- Decisions 在没有共同 follow 且共享臂存在正常出口时保留开放 if/else，
  不再要求 fallback 也存在正常出口。fallback 自身 return/throw 不能证明
  共享臂会提前终止。通用正常出口摘要、所有原始边与独立校验均保留，
  无样本名、opcode 序列、块形状或寄存器补丁；没有放宽 verifier。
- normal_shared_exit 四种编译配置全部完整输出；冻结旧 CLI 四配置均拒绝。
  每配置 1,056 项 Node 观察、2 个源码变异，覆盖短路守卫、return、循环、
  getter/receiver、catch 及各观察点异常。原生增加 2/200/201/400/800、
  分支交换、边拆分、共享臂混合正常/abrupt 出口、精确及少一工作/内存预算。
  固定编译 35/35（62.542s），重建后的相关 CTest 4/4（1.99s）。
- Wake 仍未完整：现推进到普通流方法 4414064 PC195 的
  CallReferenceError:kNotInline，callee property op65（PC155，block7）、
  call op82；属性读取保留为 kRoot/kCrossRegionValue。独立
  o.method(v?.field,0) 的 default/O0 都通过，不能据此放宽所有跨区域引用。
  下一步检查该真实方法的 normal reference route 的依赖、使用与效果顺序。
- 28 条定向目标仍 25 完整 / 3 拒绝，原有 25 份源码逐字节不变，14 mjs
  Node --check。全量 big/语料/RSS 继续暂停，总目标未完成。
  证据 build/review/codex-wake-control/：typed-location2.log、ownership.log、
  ports.log、fixture-before.json、fixture-final.log、fixed-final.log、ctest-final.log、
  final-batch/comparison.json、call-location.log、call-instructions.jsonl、argument-*。

## XRiver 可选结果跨语句传递完整输出（2026-11-14）

- XRiverExtension4AccountBase（4409713）已完整输出。28 条定向记录现为
  25 完整 / 3 拒绝：WindowSizeClass、WakeSchemeInterceptor、Network。
  原有 24 条均保持完整，其中 23 份源码逐字节不变；ReportActive 两段条件
  语句进一步合并为可选链。14 份 mjs 经 Node --check。全量 big/语料/RSS 未恢复。
- statement summary 携带已完成私有赋值及投影值，跨透明块保留该信息，
  支持有返回值及丢弃结果两种观察。共同 ownership 索引证明读取范围、无捕获、
  continuation 无改写；最终投影完成后统一扫描所有被删绑定的剩余读取，
  复用 guarded callee 的省略证明，补齐前轮实验缺失的实参/计算属性检查。
  嵌套赋值的旧组合路径也受同一最终证明约束。后续值覆盖摘要时保留原始
  store 效果，不能丢失其 RHS。没有增加样本名或固定图形/寄存器匹配。
- 原生覆盖 1/200/201/400/800、前置/嵌套赋值、分块、丢弃结果、精确与少一
  内存/工作预算；保留实参或计算属性读取的反例拒绝。固定编译套件 34/34
  （60.446s），相关 CTest 6/6（22.10s），包含固定 big hash 的单记录回归。
- optional_result_transport 的 default/API12 每配置 76 项独立运行观察、
  3 个源码变异；冻结旧 CLI 均 TreePrintError 拒绝。O0/API12-O0 仍在更早的
  CallReferenceError:kNotInline 阶段拒绝，manifest 明确保留其未完成状态。
  ReportActive 实际 async 回调从前后输出中提取，对独立命令式模型比较
  16 项 getter、this、异常、Promise/thenable 场景通过；不是整应用运行验收。
- 证据 build/review/codex-optional-transport/：build-native-final.log、
  fixed-final.log、ctest-final.log、record-before.log、default-before、api12-before、
  report-callback-check.mjs/log、final-batch/comparison.json。临时 printer 诊断
  已撤回并重建正式工具。big.abc 总目标仍进行中。

## XRiver 值传递实验与尚缺证明（2026-11-14）

- 在 b6a18580 上试验 statement summary 携带已完成的私有赋值，由后续
  optional projection 消费其 RHS。独立 guardedField 的 default ABC 从拒绝
  变为完整输出；11 个 Node 差分场景覆盖 null/undefined、getter/调用/字段异常、
  不可调用值、返回 nullish 与 this 身份，全部通过。仅为实验，不是生产验收。
- XRiver（4409713）仍拒绝于方法 4410177 的 TreePrintError:kUnsupportedContext，
  写出位置由 577 推进到 1313 字节；不能把越过原拒绝点算作记录完成。
- 审查发现 PrivateReads::Within 只证明读取都在 continuation 内，不能证明
  这些读取都被语法投影消除。若保留的实参或计算属性读取临时值，直接删除
  赋值会丢失其值。下一步需要基于最终保留/省略 ownership 的使用证明，或
  保留赋值并证明扩展写入域与 storage coloring 的兼容性；不能加局部模式绕过。
  现有嵌套 AssignmentExpr 的 ComposeOptional 路径也需用此反例检验。
- 实验生产修改已撤回，正式 CLI 已重新构建，当前仍为 24/28 定向完整。
  build/review/codex-window-size/ 保存 transport-experiment.patch、transport-probe、
  transport-runtime.mjs/log、transport-xriver/manifest.json、transport-restored-build.log。
  全量 big、语料及 RSS 暂停状态不变。

## 模块绑定命名与命名空间重导出（2026-11-14）

- antuser_platform/Index（4414852）已完整输出。28 条目标为 24 完整 / 4 拒绝，
  原有 23 份源码逐字节不变，13 份 mjs 经 Node --check。剩余 WindowSizeClass、
  XRiver、WakeSchemeInterceptor、Network；没有恢复全量 big、全语料或 RSS。
- 共用模块绑定命名器为不能直接作为源码标识符的元数据名生成无碰撞名称，
  覆盖普通导入、命名空间导入和本地导出。导入与本地存储分开编号；有效名称
  保留，原始 guard 仍与原元数据比较，NameEvidence 在 enclosure/tree 中一致验证。
  不依据 =ens0 等编译器名字模式恢复语义。
- GETMODULENAMESPACE 按请求选择第一个命名空间别名，保留所有导入声明及
  普通槽位读取。依据固定 OH7 SourceTextModule::GetModuleNamespace 的缓存身份；
  缺失别名、非法请求、加载方式与绑定证据错误仍拒绝。
- namespace_reexports 四种编译配置，每配置 15 项运行观察及 3 个源码变异，
  检查命名空间身份、实时值、只读性和名称碰撞；冻结旧 CLI 四配置均拒绝。
  原生覆盖 200/201/400/800 别名、精确及少一预算和伪造名称证据。
- 固定编译套件 33/33（61.129s）。相关原生与真实记录 CTest 9/9（10.40s），结果见
  build/review/codex-module-bindings/ctest-final.log；真实记录固定输入 hash，
  不将 Node 差分或语法检查冒称应用运行验收。其他证据在同目录的
  fixed-final.log、fixture-final.log、record-before.log、final-batch/comparison.json。

## 可选成员调用接收者身份统一（2026-11-14）

- GuardedReceiver 与普通 Receiver 共用 AnalyzeValueIdentities 的惰性索引；
  可选调用不再要求 member base 与调用接收者的 SSA 编号相同。原成员的
  实际 AST 基对象通过 Input 的通用操作数对应证明，取代 producer 种类白名单。
  原始 receiver use、快照/guard 所有权、求值/异常顺序仍保留；没有重读 getter。
- optional_member_calls default/O0 新增赋值、保留结果与条件合流接收者；
  每配置 123 项运行观察和 3 个错误接收者/重复读取/丢失接收者源码变异。
  冻结旧 CLI 对新增样本均因 TreeSemanticError:kOperand 拒绝。原生追加
  guarded member 的实际解码样本和仅篡改 AST 基对象、保留 ownership/origin
  的拒绝检查。固定编译 32/32（61.156s），相关 CTest 2/2（2.77s）。
- XRiver 的方法 4410177、4410609 不再失败于接收者语义检查，但整记录
  仍在方法 4410177 的 guarded call 打印处拒绝。条件调用结果先存入临时
  变量再进入另一可选访问时，statement nullish projection 尚未组合该值
  传递；不能以普通调用或重复成员读取代替。独立 try/optional-chain 探针
  default 复现打印拒绝，O0 另有 CallReferenceError:kNotInline，均未计入通过样本。
- WindowSizeClass 已确认原始初始化与作用域证明通过；BuildClassSelfClassDraft
  的 initializer 4388742 PC15 因 LiteralError:kReceiver 拒绝。该静态字段
  从本地环境读取捕获的 this，尚缺原生字段的接收者来源与最终打印证明；
  本轮没有放宽该门禁。先前外层 kRecoveryGate 不等于这些内部证明失败。
- 28 条目标仍 23 完整 / 5 拒绝，23 份源码逐字节未变，12 mjs Node 语法
  通过；未恢复全量 big/RSS。证据 build/review/codex-window-size/ 下的
  evaluation-location.log、xriver-first.log、xriver-second.log、xriver-print.log、
  optional-before-*、optional-chain-probe*、fixed-final.log、native-final.log、
  final-batch/comparison.json。临时诊断打印已移除并重建正式 CLI。

## WindowManager 静态成员覆盖完整输出（2026-11-14）

- WindowManager（4387579）完整输出；28 条既定目标现 23 完整 / 5 拒绝，
  原有 22 份完整源码逐字节不变。12 份 mjs 经 Node --check；新增输出是
  ets，不冒称 Node 或 ArkTS 编译验证通过。全量 big/RSS 与暂停语料未恢复。
- ProjectClassDefinitions 的私有 own 定义覆盖分析扩展到静态构造函数对象。
  实际存储身份、支配、效果/异常顺序、逃逸检查保持原样；class + placement
  + key 分组分别保存静态与原型的键插入顺序。后续 DefinedMemberContext
  仍校验真实名字并拒绝静态 prototype/name/length 及 constructor；条件性
  移动证明不能独立发布源码。没有样本名、opcode 序列或固定图形分支。
- class_overload_writes default/O0 同时包含同名静态/原型成员与 try 内类；
  每配置 152 项独立源码运行观察、4 个源码变异通过。冻结旧 CLI 对两配置
  均拒绝。原生覆盖静态/原型 1/200/201/400/800、寄存器复制、块拆分、
  精确及少一预算、提前观察/逃逸、错键和键顺序反例；另验保留键拒绝与合法
  改名正例。未使用读取会暂被解释为条件性 prototype occurrence，负例将
  读取结果发布到模块以证明真实可观察性；真实名字仍由源码上下文验证。
- 固定编译套件 32/32（61.309s）；相关 CTest 3/3（8.30s），包括新增
  big_class_overwrites_test 的固定 hash 单记录完整输出检查。样本缩进整理
  后重编并重跑其差分测试；不将源码 oracle 与真实应用运行等同。
- 证据 build/review/codex-class-initializer-next/：fixed-final.log、
  fixture-final.log、fixture-before.json、ctest-final.log、record-before.log、
  final-batch/comparison.json。剩余为 WindowSizeClass、XRiver、
  WakeSchemeInterceptor、antuser_platform/Index、Network；总目标未完成。

## ReportActive 的 await 字面量完整输出（2026-11-14）

- ReportActive（4424195）完整输出，28 条定向记录现 22 完整 / 6 拒绝，
  原有 21 份源码逐字节不变。当前 12 份 mjs 均 Node --check 通过；
  10 份 ets 未变。全量 big/RSS 与暂停语料未恢复，不外推全量完成数。
- LiteralExpression 原先直接排除 kSuspending，导致已经规范化的 await
  结果在对象字段中被当成需要提前存在的 RHS，报 LiteralError:5。
  现复用既有 native AwaitExpr/YieldExpr 能力；实际 normalized coroutine
  协议、单一使用、原始效果顺序、catch snapshot、操作数和最终 AST 作用域
  验证全部保留。没有移动 await、添加局部 opcode 模板或取消可用性证明。
- 新 suspending_literals 四配置 default/O0/API12/API12-O0 均完整输出，
  每配置对比独立源码 14 项运行观察：普通值/Promise/thenable、then getter
  抛错、同步抛错、首/次 await 拒绝、resolve 后抛错、重复 settle、微任务
  顺序、对象身份、恢复后的 own 字段与继承 setter、无显式 catch 的 await。
  两个源码变异校准 oracle；最终旧 CLI 对四份样本均拒绝于原 LiteralError:5。
  原型 setter 测试清理使用 finally，不留下 Node 进程全局变更。
- 把 ReportActive 加入已有 big_phased_module_captures_test，与 context
  一起要求完整输出及 Node 语法通过。最终相关 CTest 2/2（18.90s），
  包括完整 phased_literal_test；固定编译套件 32/32（62.763s）。
- phased_literal_test 的固定 selection 数量断言在 b231b411 原代码亦失败，
  证据 native-baseline.log。删除这个表示数量断言，仍执行完整 evaluation/
  tree 事件覆盖、顺序、篡改和运行 oracle 检查；不是放宽 production 门禁。
- 生成器探针 pairs 仍被既有 FunctionEmitError:kKind 拒绝。通用 normalized
  suspension 表达式能力不替代 generator owner/protocol 验证，本轮不声明
  该生成器记录已支持；探针及失败保存在 build 下，未混入通过的编译样本。
- 证据 build/review/codex-suspending-literals/：before.json、fixture-final.log、
  build-final.log、fixed.log、ctest-final.log、record-before.log、
  final-batch/comparison.json。剩余六条为 WindowManager/WindowSizeClass、
  XRiver、WakeSchemeInterceptor、antuser_platform/Index 与 Network。

## 异常模块捕获初始化完整输出（2026-11-14）

- 定向 28 条目标现为 21 完整 / 7 拒绝，新增 context（4389355）完整源码。
  原 20 份源码逐字节不变；当前 11 份 mjs 经 Node --check。其余 10 份
  ets 保持既有产物，不冒称 Node 检查通过。没有恢复全 big/RSS 或暂停语料。
- context 与 ReportActive 的同类 CaptureCellError:3 / ScopeError:3 已消除。
  后者推进至独立的 LiteralError:5：方法 4424765 原 PC378（working355）
  在 await 返回后写入新对象的字段，随后加入数组；当前字面量 RHS 可用性
  证明仍拒绝。这是实际字节码定位，尚未修复，不能算 ReportActive 完成。
- 新 BuildPhasedModuleCaptures 使用同文件普通同步模块、实际 local slot
  和已解析普通函数目标资格；复用原始 ExceptionLocals 初始化 Commit 的
  支配事实。多源可达性从环境分配起覆盖全部异常边/循环，Euler 极值一次
  索引全部可能观察点；逐 cell 验证初始化先于所有观察，不要求同块/邻接。
  VM 资源失败排除沿用既有合同。Defined 域、未知闭包写入及真实读写/TDZ/
  family/tree 检查保持严格。无逐 cell CFG 遍历、样本或函数名分派。
- 新互相捕获的函数编译对在 default/O0/API12/API12-O0 均完整发布，
  每配置与独立源码对比 5 项运行观察及两个源码变异；旧冻结 CLI 对最终
  样本因 ScopeError:3 拒绝。真实 context 的固定 hash 回归也呈现红/绿，
  已注册 big_phased_module_captures_test；仅对单条记录运行。
- 原生元数据/作用域检查覆盖三 profile 的初始化前调用、无效 module slot、
  错误 owner、concurrent entry、精确/不足 work 与零 bytes；200/201/400/800
  条纯指令、各自拆块变体 work 为 2978/2991/5578/10778 与
  2991/3004/5591/10791。20 bytes 是单 cell 返回证明，不是峰值 RSS。
- 构建通过；固定编译套件 31/31（62.045s）。最终预算记账修正构建后，
  新四配置再次通过，相关 CTest 6/6（10.53s），含单记录回归、module
  publication window、phased capture plan、record import 及其运行 oracle。
  git diff --check 通过。初次头文件传播重编译未满足整轮五分钟目标，
  不把约一分钟的固定测试耗时冒称完整开发迭代耗时。
- 证据：build/review/codex-phased-module-captures/ 的 build-final.log、
  fixture-before-final/manifest.json、fixture-final.log、record-before.log、
  ctest-final.log、fixed.log、scaling.log、final-batch/comparison.json。
  剩余 WindowManager/WindowSizeClass、XRiver、WakeSchemeInterceptor、
  antuser_platform/Index、Network 及 ReportActive 均仍未闭合。

## 登录回调 lexical super 完整输出（2026-11-14）

- 同一项通用修复使六条登录记录完整发布：4507795 LoginAccountViewModel、
  4519528 TrustDeviceLoginViewModel、4539206 LoginInputAccountViewModel、
  4542884 LoginInputPageViewModel、4563000 LoginLaunchViewModel、
  4585510 LoginVerifyViewModel。28 条定向目标从 14 完整提升至 20 完整，
  原有 14 份源码逐字节不变，包含 Decorators/LazyArray/EasyRpc。余下
  8 条仍拒绝，不是全 big 统计；全量 big/RSS 和暂停语料均未恢复。
- 从实际 CreationTreeContext 的 kCurrentFunction home 输入与 arrow
  callable 建立 kLexicalClass 条件义务，普通函数切断词法继承。
  VerifyFamilySuper 独立从最终树、捕获别名和所有写入推导 receiver
  身份，并对应到外层类 home 的 this；最终 PreparedFamily 从实际根
  上下文和构造后的父子关系再次核对 home，单函数入口未获无证据授权。
  原捕获/操作数/调用 Reference、computed key 与 store RHS 顺序保持校验。
- 初始化证明单独闭合：共同 reset-aware must 检查捕获创建时本次作用域
  的绑定初始化，避免省去 TDZ 读取异常；all-read liveness 以全部捕获
  创建为额外查询，只忽略没有任何读取/捕获观察的空声明 undefined 值。
  不删除源码声明或写入，不要求单一写入支配、固定寄存器、同块或邻接。
  双分支初始化、初始化前捕获、遗漏一臂初始化和非空 TDZ 声明均有原生用例。
- 新增 lexical_super 编译对：default/O0/API12/API12-O0 四配置完整输出，
  每配置与独立源码执行对比 21 个观察项；覆盖嵌套/异步/try-catch 箭头、
  getter/setter、借用方法和强制错误 call receiver、动态修改/清空 prototype。
  三个源码语义变异（错误 receiver、固定 Base.prototype、this 属性查找）
  均被 oracle 区分。变异用于校准 oracle；实际反编译输出另行执行对比。
- 新增 big_lexical_super_test，仅以固定 hash 的 big.abc 为引擎输入，
  定向输出上述六条并逐一 Node 语法检查。冻结 d5d18206 CLI 六条均因
  原 TreeFlowError:1 拒绝；最终 CLI 六条均通过。实际业务依赖与 Ark 运行
  未执行，完整发布/Node 语法不等同这些业务路径的设备执行证明。
- 最终构建通过；固定编译套件 30/30（60.430s）；相关 CTest 6/6
  （15.53s，含 lexical_super、super_read/store、capture_tree、
  family_enclosure 和六记录回归）；定向 28 条最终复测仍为 20/28。
  批次中的 10 份 mjs 均经 Node --check；其余 10 份 ets 与既有产物相同，
  不将 Node 不支持的 ets 扩展名声称为本轮语法验收。
- 原生深链 200/201/400/800 的 work 为 9869/9921/20555/42729；
  共享根捕获、包含共同初始化/liveness 的宽族为 75928/76334/158166/329632，
  对应预算字节 707348/708274/1412696/2823436。另测精确/不足 work、
  零字节、错误 home/捕获来源、普通函数隔断、子函数改写及未准备类的拒绝。
  未准备类负例不是已准备类的写入变异测试，不能混称覆盖。
- 证据：build/review/codex-lexical-super/ 的 record-before.log、
  init-records.log、ctest-final.log、fixed-final.log、scaling.log、
  final-batch/manifest.json 与 final-batch/comparison.json。无诊断插桩。
- 下一组仍是 WindowManager/WindowSizeClass 的类初始化与 self、
  context/ReportActive 的捕获 scope、XRiver/Network 的语义证明、
  WakeSchemeInterceptor 的异常控制和 antuser_platform/Index 的发布失败。
  本轮未把这些不同根因视为完成；继续按共同根因成组推进。

## EasyRpc短路条件前缀完整输出（2026-11-14）

- 新选16条历史失败记录，当前基线仅DisplayAnimationView已完整；此次
  EasyRpc记录4419798新增完整源码。与上一批12条合并，28条目标从
  13完整提升到14完整，原13份源码逐字节相同；剩余14条仍拒绝。
  这不是全big计数，全量big/RSS及暂停语料仍未运行。
- executeAsync方法4420440原TreeFlowError:1由表达式重复拥有引起：
  原PC212的布尔快照同时被已验证selection prefix和decision RHS
  生成独立根。普通块已有prefix所有权处理，EmitDecisionBlock漏用。
  两种生成位置现共用OwnedExpressionPrefix查询；TreeFlow从独立
  重建的selection/literal证书核对同一归属，不再要求第二个逗号前缀。
  删除/复制事件、顺序、scope/catch、SSA与操作数验证均未放宽。
- 添加big_decision_prefix_test，按内容hash验证本地样本，只导出该
  记录并要求完整源码和Node语法通过；缺本地样本明确skip。07734738
  基线CLI稳定失败于原所有权错误，当前通过，记录级回归已接入CTest。
  这是发布/语法验证，不是实际EasyRpc业务或Ark执行证明。
- 原生phased_decision_prefix新增16种捕获布尔前缀变体：runtime truth
  指令、复制、拆块、正反分支、不同保存寄存器，以及求值与分支之间的
  可观察读取。复用顺序/异常边/缺失与重复位置的负例、精确/不足预算。
  这些补充覆盖本身在基线也通过，实际bug的红绿证据来自真实记录，
  不能把补充覆盖声称为最小复现；已有200/201/400/800规模测试保留。
- 构建通过；相关原生3/3（13.91s），固定编译套件29/29（61.631s），
  CTest记录回归1/1（8.38s），git diff --check通过。诊断插桩均撤销。
  证据build/review/codex-big-next-records/的prefix-final-build、
  prefix-native-final、prefix-fixed-final、record-regression-before、
  registered-test日志与final-batch/comparison.json。
- 登录组进一步定位了4508114：TreeStructure在super MemberExpr的
  home-object/方法身份条件拒绝；FunctionContext仅给类上下文根保存
  home object，DEFINEFUNC子创建未证明继承。后续须沿真实创建链证明
  lexical home与receiver，再贯通syntax/operand/family publication。
  尚不能把所有相同错误编号都归为同一个根因，也不能仅放宽语法门禁。

## LazyArray完整源码与数组分配位置（2026-11-14）

- 12记录目标批次现12/12 source_complete=true；LazyArray记录4380458
  新完成，其余11份源码（包括Decorators）逐字节不变。LazyArray.mjs
  通过Node语法检查；这不是该真实应用在Ark/设备上的执行验收。
  全量big/RSS与暂停语料未恢复，不能外推全big完成数量。
- SinkArrayAllocations在normal SSA简化后、module/capture分析前使用
  共同identity/availability、支配树LCA及非循环执行次数证明，延后无
  语言异常的fresh array allocation。全部实际use、构造输入依赖及
  live copy约束位置；getter/call/spread/异常出口不移动。重映射操作
  身份和输入PC对应，事务式独立验证uses/SSA后发布；预算失败原图不变。
- 首次广泛移动分配使已有成员调用失去表达式所有权，探测拒绝因此增加；
  最终通过输入依赖位置约束修正，未放宽CallReference/receiver检查。
  normal/phased域、循环生命周期与跨数组共享依赖森林的覆盖限制记录
  于algorithms.md，保留原位置不代表相关语法已经支持。
- 条件spread新增late.js的default/O0/API12/API12-O0四个固定正例，
  强制完整输出；与原有四个early正例分别通过528观察/6mutants执行对照。
  原source.js中的buffered-prefix chosen仍因汇合前cursor读取拒绝，
  其四个明确预期拒绝保留。不能把允许拒绝的测试通过当作源码恢复。
- 原生覆盖真实phi、循环目标身份、live copy、单块/逐操作拆块、
  200/201/400/800、映射完整性、精确/不足work及零内存预算。
  拆块组工作104734/105257/211736/428138；无逐数组CFG遍历。
- 最终构建通过；原生array_initialization_test 1/1（0.37s），固定编译
  套件29/29（58.495s），条件spread专项1/1（1.250s）；git diff --check
  通过。以上是定向构建/验收，未宣称本次全部开发墙钟低于五分钟。
- 证据build/review/codex-big-object-accessors/array-motion-final-*的
  build/native/fixed/conditional日志、final-batch/manifest.json与
  comparison.json；array-motion-verified-fixtures/results.json保留
  八份实际反编译输出的528/6执行结果，array-motion-scaling.log保留成本。

## Decorators完整源码与签名创建消费（2026-11-14）

- 已移除函数默认值的临时ProjectDefaults门禁。Decorators记录4372490
  （45个方法）现source_complete=true；这是现有源码发布契约的完成，
  不是Ark设备执行或全big验收。12记录目标批次从10/12提升至11/12，
  其余十份源码逐字节相同；剩余LazyArray的ArrayInitializationError:10
  不变。全量big/RSS/暂停语料未恢复。
- 原始默认值按创建OpId建立已验证的entry索引，检查完整性、唯一性与
  顺序；FunctionCreationExpression用O(log P)查询签名创建并核对实际
  参数身份，拒绝与body重复消费。BindCaptureAliases、VerifyCaptureTree
  和BuildFunctionFamily共同使用此查询；未伪造removed操作的body映射。
  构建O(P log P)、存储O(P)，索引与比较工作纳入预算。
- 原生测试覆盖闭合/外部捕获、混合来源、200/201/400/800规模、索引
  缺失/越界/重复/乱序、错误参数及重复body映射；保留原捕获身份与
  作用域检查。新的closed_function_default四种固定编译样本均完整
  反编译并执行76项观察，四个语义mutant均被检出：默认闭包身份、
  nullish错误替代、可变默认参数更新和外部捕获更新。
- 同次调用早期参数的可变共享仍未完成：cell_closure_default及
  captured_function_default六个原有样本现明确在DefaultSignatureError:6
  拒绝。预期诊断按新实际拒绝更新，未把拒绝当成功，也未放宽源码
  differential。新增正例不覆盖这一未完成义务。
- 构建通过；固定套件29/29通过（61.425s），随后扩展外部捕获的最终
  四模式专项再次通过（0.331s），并保存最终76观察/4mutants结果。
  原生最终3/3通过（2.58s），git diff --check通过。
- 证据build/review/codex-big-object-accessors/signature-creation-location-*
  的build、native-final、fixed-final、closed-outer日志，
  final-batch/comparison.json及fixtures-final/results.json。当前工作
  已跨过Decorators的完整发布边界，后续转向LazyArray条件spread输入
  与先前求值的执行顺序，不能提前把late phi输出为undefined。

## 函数默认值的调用事件保留（2026-11-14）

- OriginalParameterDefault现使用typed variant区分捕获读取和函数创建；
  后者保留真实child owner和有序捕获SymbolId。RetainParameterDefaults
  在独立签名验证后保存原始输入；VerifyParameterDefaultInput重验原始
  参数控制/异常证明及实际签名节点、子函数和捕获身份。
- VerifyParameterDefaultFlow验证缺参路径上的真实创建事件、正常提交、
  调用者异常出口和精确捕获事件集合，拒绝错位提交、漏项/额外项及身份
  篡改。FunctionExpr捕获范围自身完整，不额外要求无关类体的全局捕获
  capability完整。共同适配器保留Required动作的保守throw边；事件
  effect仍按源码契约将分配资源失败排除，不能把该边称为语言异常。
- ABI默认值语法允许FunctionExpr，继续核对原生length及正式参数读写。
  测试覆盖闭包/混合捕获、外部捕获、原始创建可抛/不可抛、200/201/
  400/800、精确/不足工作预算及身份/effect/控制事件篡改。
- 临时移除ProjectDefaults门禁的真实探测：Decorators父方法4373794
  通过本轮保留及ABI验证，下一失败在子方法4372964的
  FunctionTreeError:10 / TreeObligation:12(kCapture)。capture_tree.cc
  VerifyCaptureTree仍通过parent.flow.expressions[cells.creation]找
  创建，而签名来源的原操作已从body移除；需要独立的、可索引且核对
  原始发生点的签名创建定位，不能伪造残余body操作。
- 探测时12记录仍10份完成源码逐字节不变；六个固定样本仅因预期拒绝
  诊断变化失败（28项测试中的两个case组）。未修改预期或放宽断言。
  已恢复发布门禁，保留本轮通过的内部能力；共享可变参数绑定仍是
  后续门槛，不能把父函数通过当作完整记录验收。
- 最终构建通过；原生cell_parameter_default/family_cells/function_input
  3/3通过（3.52s），固定编译回归28/28通过（58.963s）。恢复后的
  12记录仍10/12，十份源码逐字节不变，两项拒绝不变。git diff --check
  通过。全量big/RSS/暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/signature-function-recovery-*
  的restored-build、native-restored、fixed-final日志，以及
  restored-batch/comparison.json。abi-probe/manifest.json和
  final-batch/comparison.json是移除门禁的诊断证据，不是最终发布状态。

## 函数默认值的真实签名表达式（2026-11-14）

- BuildDefaultSignature现按真实SignatureFunctionBinding构造FunctionExpr，
  使用已有child owner和捕获CellId，不构造或猜测子函数体。参数索引
  独立检查发生点、参数归属、排序与唯一性；TreeFlow把捕获映射到同一
  源码SymbolId，VerifyDefaultSignature独立检查实际节点/范围/身份。
- 参数初值的结构/打印语法支持闭包创建，并复用正常闭包作用域和所有权
  遍历。外部捕获可以通过；body-local副本在参数作用域不可见，仍拒绝。
  尚未解决默认闭包与函数体共享的原生可变参数绑定。混合函数/捕获来源
  的验证改为按parameter查找默认值证据，修正原来捕获列表位置索引全体
  默认值的错误假设。
- 测试包含无捕获、纯签名外部捕获(binding_demands)、混合来源、局部
  不可见捕获，200/201/400/800规模，以及错误child/creation/parameter、
  缺失/额外绑定、捕获身份篡改、构建与验证精确/不足工作预算和零内存。
  验证签名与残余语义成功后，RetainParameterDefaults仍必须拒绝函数
  来源：调用期事件保留尚未实现，不能把签名证明当作最终源码验收。
- 对真实Decorators做了临时集成探测：移除ProjectDefaults门禁后方法
  4373794已通过签名构建，随后返回DefaultSignatureError:9
  (kCellParameterRecovery)。probe/manifest.json及probe-build/probe日志
  是诊断证据，不是完成结果；探测后恢复门禁并重新构建。
- 最终原生8/8通过（2.64s）：cell_parameter_default、family_cells、
  function_input、default_candidates、parameter_expression、string_defaults、
  function_expression、tree_structure。固定编译回归28/28通过（59.490s）。
  恢复后的目标第二批仍10/12，十份完成源码逐字节相同，两项拒绝不变。
  全量big/RSS/暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/signature-function-syntax-*
  的restored-build、test-final-build、native-final、fixed-final日志、
  final-batch/comparison.json和probe/manifest.json。下一步扩展
  OriginalParameterDefault的typed来源，保留真实函数owner/捕获身份，
  使VerifyParameterDefaultInput及VerifyParameterDefaultFlow分别检查
  创建与读取事件、正常提交和实际异常出口。恢复完成后再重试真实家庭
  发布及child/name/ABI验证；不能跳过这些后续关卡。

## 签名与函数体创建的唯一消费（2026-11-14）

- PartitionDefaultFunctions把已重绑定的实际家庭发生点分配给函数体或
  参数签名，SignatureFunctionBinding保留typed ParameterId、真实child
  owner和捕获CellId顺序。默认所有者独立验证原始/残余对应；按创建OpId
  建索引并线性合并，不假定参数顺序等于操作存储顺序。
- VerifyDefaultFunctions独立核对输入发生点与两类输出，拒绝签名漏项、
  重复、乱序、错误参数/子函数/捕获身份、缓冲对象属性混入和重复消费。
  普通创建必须仍live；移交签名的removed创建不能进入函数体。原始绑定
  本身仍是条件性的子函数/捕获义务，不是已验证源码。
- family_tree将普通分配传给求值及重试，将签名分配交给
  DefaultSignatureContext。原完整家庭列表保留，未删除子函数或捕获
  证据。ProjectDefaults及签名构建/验证继续保留源码发布关卡。
- 测试覆盖真实重绑定的本地/外部捕获读写、捕获单元篡改、混合一个签名
  与多个函数体创建，以及多个签名、复制/拆块变体。200/201/400/800
  验证工作/存储增长和精确/不足预算。消费端明确验证拆分后的列表通过
  BuildEvaluationPlan/VerifyEvaluationPlan，原未拆分列表拒绝。
- 最终构建通过；family_cells_test、cell_parameter_default_test、
  function_input_test共3/3通过（2.11s）；固定编译回归28/28通过
  （60.492s）。目标第二批仍10/12，十份源码逐字节不变，两项拒绝相同。
  证据build/review/codex-big-object-accessors/signature-function-ownership-*
  的final-build、test-final-build、native-final、fixed-final日志和
  final-batch/comparison.json。全量big/RSS/暂停语料未恢复。
- 后续必须构造/验证真实FunctionExpr，结合TreeFlow把捕获CellId映射到
  参数求值作用域可见的SymbolId。仅有body-local副本不能证明默认闭包
  与后续函数体共享可变参数；不能用空捕获白名单代替作用域义务。
  parameter_recovery的OriginalParameterDefaults及事件验证仍仅接受
  capture/SymbolExpr，需要typed函数来源和真实创建/异常事件对应；
  default_signature_verify的混合来源索引也需按参数关联，不能按捕获
  列表位置索引完整默认值列表。Decorators尚未恢复，LazyArray缺口未改动。

## 签名创建的家庭存储需求（2026-11-14）

- CellPlan新增typed CellStorage binding_demands，表示签名所有者的存储
  义务，不伪造残余体读取、初始化或源码作用域。AllocatedCell必须对应
  当前有效环境分配和合法槽位；零访问单元仍必须有明确需求，独立验证
  拒绝缺失需求、错误分配/槽位及不足预算。
- PlanFamilyCells每个签名所有者只验证一次封闭投影，再按真实创建的
  原始环境解析子函数需求，通过稳定allocation OpId映射残余单元；
  向外捕获继续逐层转发。捕获domain和来源证据按原有规则合并，实际
  CapturePlan、初始化与源码作用域义务未被存储拓扑替代。
- 普通求值构建、重试及独立验证保留这些需求；family_tree从家庭单元
  计划传入。分阶段接口未新增签名创建支持。源码发布关卡仍保留，下一步
  区分签名/函数体FunctionBinding消费，构造验证真实FunctionExpr，并
  证明默认闭包与函数体共享的可变参数绑定。
- 字节码测试覆盖本地参数/跨层转发的读写四种组合，并验证家庭汇总、
  CaptureCells、求值重建和独立验证保持同一单元。覆盖缺少DefaultBody、
  精确/不足工作预算和200/201/400/800存储规模。修正旧cell_plan_test
  对已省略读取的空optional解引用：只允许已证明的kElidedPure读取缺少
  表达式，仍调用独立求值验证；没有修改生产省略规则。
- 最终构建通过；原生family_cells_test、cell_plan_test、function_input_test、
  cell_parameter_default_test共4/4通过（2.70s）；固定编译回归28/28通过
  （62.843s）。目标第二批仍10/12，十份完成源码逐字节相同，两项拒绝
  不变。全量big/RSS/暂停语料未恢复，不能把本轮视为Decorators完成。
- 证据build/review/codex-big-object-accessors/signature-family-demands-*
  的final-build、test-final-build、native-final、fixed-final日志以及
  final-batch/comparison.json。早期测试断言修正的中间失败不计作最终通过；
  old-binary.json只是历史可执行文件对照，不是HEAD基线验证。

## 签名创建的原始环境与捕获绑定（2026-11-14）

- DefaultBody为签名创建保留一次原始ValueEnvironments和环境到分配OpId
  的索引。独立源对应验证检查该环境和索引；它们只表示原始拓扑，不是
  源码参数作用域证明。缓存构建在两份保留图分配之前完成，避免临时
  scratch与图存储重叠；原有精确构建预算测试保持通过。
- CaptureParent携带可选的封闭DefaultBody。普通/分阶段创建仍用原有
  live映射；签名创建必须匹配原始指令、方法/种类/长度/home/cache元数据、
  retained origin、残余删除状态和修订。Rebase用原始环境解释捕获深度，
  经真实分配OpId映射残余CellId，未混用环境或单元编号。
- 原始CapturePlan/VerifyCapturePlan继续证明实际输入捕获，再独立将
  原始分配映射与工作捕获目标比较；没有跳过初始化、deferred或单元身份
  检查。每个创建的索引查找为对数成本，环境分析不按子函数重复构建。
- 新字节码导入测试覆盖无捕获和捕获可变参数的默认函数，BindCaptureCells、
  VerifyCaptureCells与BindCaptureEvaluation均成功，后者目标与参数的
  残余单元相同。缺少签名证据、错误方法、过期修订、删除记录带分配效果、
  缓存环境/分配索引篡改和预算不足均拒绝。
- 这不是Decorators源码恢复完成：PlanFamilyCells仍需汇总签名创建的
  descendant需求，随后区分签名与函数体FunctionBinding消费并构造/验证
  FunctionExpr。源码签名及共享参数绑定未满足前仍拒绝发布。
- 最终构建通过，function_input_test与cell_parameter_default_test原生
  2/2通过（2.70s），固定编译回归28/28通过（61.193s）。第二批仍10/12，
  十份完成源码逐字节不变，两项拒绝完全不变。全量big/RSS/暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/signature-creation-capture-*
  的final-build、native-final、fixed-final日志与final-batch/comparison.json。
  后续先处理family_cells.cc对graph.input.sites及CellDemand的live创建假设，
  保留签名创建的原始环境捕获需求；不能把声明的存储需求伪装成残余访问。

## 默认函数创建的残余体与签名所有权（2026-11-14）

- DefaultBody::BuildCellParameter现可为真实函数默认值构建封闭残余体，
  分开保存SignatureCreation与SignatureCapture；创建保留参数、OpId和
  原始指令site，真实方法/环境/效果由共享不可变原始图持有。按site排序
  索引查询，未添加按名字、PC或固定序列的生产分支。
- 残余体把创建及相应初始化操作移交签名，移除工作输入映射，保留真实
  异常事件；非抛出创建没有伪造guard/exit。独立验证重建原始证明与两套
  存储，检查原始site映射、origin、删除状态/效果、初始化formal到本地
  单元的提交，以及混合来源的事件数量和身份。
- 尚未发布函数默认值：家庭重绑定仍以残余图live creation为入口，
  必须用SignatureCreation定位原始环境后再证明捕获映射。家庭入口和
  签名构建/验证保留显式关卡，拒绝的已构建投影也计费；没有把残余体
  对应证明当作完整函数签名或共享参数作用域证明。
- 原生测试增加函数/捕获来源混用、抛出/非抛出创建、错误参数/创建/site、
  原始映射错误、异常事件替换、origin及删除效果篡改；复制/拆块与
  200/201/400/800规模覆盖继续执行。嵌套分析的临时scratch不等于返回
  的存储计费量，测试不把该量当作最低峰值预算或RSS证明。
- 构建通过；cell_parameter_default_test通过1/1（0.96s），固定编译
  回归28/28通过（60.522s）。第二批仍10/12，十份完成源码逐字节不变，
  两项拒绝也完全不变。全量big/RSS/暂停语料仍未恢复。
- 证据build/review/codex-big-object-accessors/function-default-residual-*
  的final-build、test-final-build、native-final、fixed-final日志和
  final-batch/comparison.json。下一步处理PlanFamilyCells/BindCaptureCells
  对残余live creation的假设，按原始创建环境解析捕获并映射回残余单元，
  然后区分签名与函数体的FunctionBinding消费，最终验证实际FunctionExpr
  和默认闭包/函数体共享的参数绑定。

## 默认函数创建的原始初始化证明（2026-11-14）

- CellParameterSource用variant区分CellParameterCapture与
  CellParameterFunction。后者记录真实creation OpId；复用复制身份、
  def-use、支配/后支配及缺省分支区域证明，不依赖函数名、PC或相邻
  指令形状。独立验证检查存储身份、执行次数、额外观察与异常出口。
- 这只证明原始IR初始化关系，不证明函数体、捕获、签名作用域或移动
  合法性。DefaultBody与保留恢复验证明确拒绝函数来源发布；没有生成
  假回调或用占位默认值替代真实函数。源码关卡仍待完成。
- 诊断用creation位置替代不存在的outer/read/guard，序列化边界拒绝
  混合两种来源。原生测试覆盖复制、拆块、provided路径拆块、
  200/201/400/800规模、精确预算和不足预算、错误来源/边/异常以及
  额外观察，且检查原始证明成功仍不能发布DefaultBody。
- 构建通过；原生cell_parameter_default_test通过1/1（0.84s）。
  第二批仍10/12，十份源码逐字节不变，LazyArray拒绝不变；Decorators
  原始初始化证明通过，诊断记录真实creation，源码仍FunctionAbiError:7。
  cell_closure_default四模式和captured_function_default两模式同步更新
  诊断金样，仅此证据变化，拒绝类别/原因/方法保持不变。
- 证据build/review/codex-big-object-accessors/function-default-proof-*
  的final-build、test-build、native、targets日志及batch/comparison.json。
  固定回归初跑仅两份captured_function_default诊断金样过时，已更新；
  最终固定回归28/28通过（60.234s），见fixed-final.log。
  全量big、RSS及暂停语料仍未恢复；目标批次结果不是全量验收。
- 下一步接通signature中的真实FunctionBinding/FunctionExpr及对应
  消费归属、异常事件，证明默认子闭包与body闭包共享可变参数绑定。
  当前签名SymbolExpr和逐项guard假设仍是明确的实现缺口。

## 参数初始化关系与捕获证据分离（2026-11-14）

- CellParameterDefault中的incoming cell、地址、读取和TDZ guard收拢为
  CellParameterCapture，发现、独立证明、residual、恢复流及原生变异
  检查同步使用该类型。参数entry/local/test/store/join仍是独立的初始化
  关系。没有新增函数创建来源或放宽任何准入条件；这是后续来源variant
  的表示准备，不是Decorators恢复完成。
- 加强cell_closure_default：默认闭包捕获较早参数后，函数体重写该参数，
  默认闭包必须立即观察到新值，而另一次调用保持独立。若默认闭包读取
  parameter环境、函数体却写入复制的body cell，这个反例会检出错误。
  四份ABC由更新后的源码重新编译并固定哈希；原始big及语料输入未改。
  独立模型现76项观察、5个mutant，仍decompiled=false/明确拒绝。
- cell_parameter_default_test通过1/1（0.80s），包含200/201/400/800、
  原/变异证明、residual、signature和预算边界。固定编译28/28通过
  （61.119s）。第二批仍10/12，十份源码逐字节相同，两项拒绝也相同。
  未恢复全量big/RSS/暂停语料，无Ark/device执行证明。
- 证据build/review/codex-big-object-accessors/default-capture-type-build.log、
  default-capture-type-native.log、default-capture-type-fixed.log与
  default-capture-type-batch/comparison.json。
- 下一步不能只在Discover接受函数producer：evaluation.functions按原
  creation提供真实FunctionBinding，但残余图移除该creation后，其消费
  必须显式归属signature；同时默认子闭包与body子闭包必须共享同一
  native参数绑定。DefaultSignature和ParameterRecovery的SymbolExpr
  假设及一对一guard exit仍待按来源分开，现阶段保持发布拒绝。

## Decorators默认函数的真实缺口（2026-11-14）

- 目标方法4373794的参数3/单元0，缺失值分支PC36实际创建方法4372964；
  子函数由LDFALSE/RETURN返回false。当前OuterBinding拒绝不表示外部
  变量已经被发现：CellParameterDefault::Discover把所有fallback producer
  当成IncomingCell load+guard，在函数创建上失败。没有解除该检查。
- 新cell_closure_default四模式default/O0及API12源码/ABC固定哈希，
  均复现FunctionAbiError:7及参数3的OuterBinding拒绝。bind覆盖闭合
  默认函数和返回闭包对默认参数的读写；captured覆盖默认函数捕获先前
  参数。源码不进入引擎，仅供独立oracle；成功输出后自动要求源码差分。
- 独立模型以函数体显式初始化和rest参数模拟，不使用默认参数语法。
  70项观察和4个mutant检查length、遗漏/undefined/null区别、每次调用
  新函数身份、回调实参/receiver、异常身份、可变参数共享及前参数捕获。
  当前decompiled=false，是source oracle+拒绝回归，未恢复Decorators。
- 需要贯通的现有假设已记录在夹具README：CellParameterDefault强制
  outer/read/guard，DefaultBody要求每个default恰有capture及guard exit，
  DefaultSignature/ParameterRecovery只接受SymbolExpr。ParameterExpression
  原有路径也没有函数创建。仅允许FunctionCreation会在后续失去真实
  family occurrence、参数scope/cell身份或异常对应，不能作为修复。
- 专项1/1（0.122s），固定编译28/28（58.468s）通过。生产代码与工具
  未改，本轮未重跑big定向批次；最近结果仍10/12。未恢复全量big/RSS/
  暂停语料，无Ark/device证明。下一步实现typed默认来源及真实函数
  signature/family绑定，不以虚构函数体或dummy undefined签名替代。
- 证据build/review/codex-big-object-accessors/decorators-default-instructions.jsonl、
  decorators-default-closure.jsonl、cell-closure-default-*/manifest.json、
  cell-closure-default-compiled.log及cell-closure-default-fixed.log。

## Utils惰性条件中的for-in键（2026-11-14）

- Utils实体4385323已source_status=0/source_complete=true，第二批由
  9/12提升至10/12；原九份源码逐字节相同，Decorators/LazyArray拒绝
  不变。输出for-in-lazy-batch下的Utils.mjs；不代表全部big完成。
- 原失败方法4385778/PC110是native for-in键的纯复制，在PC108决策
  右侧被当作缺失独立表达式。构造器复用EmitEnumeration映射真实循环；
  FlowCheck独立验证原操作CanErasePureOp和IndexPlacements绑定的
  同一ForInStmt。不是忽略kForInEvent，获取/推进等效果事件不会因此
  进入表达式；原作用域、异常、键提交、循环消费者义务保持。
  新处理每操作O(1)，无新图遍历、索引或分配。
- for_in_lazy_key四份default/O0及API12固定ABC均要求完整成功，每份
  2340场景、3个mutant通过：继承/自身键、不可枚举排除、惰性flag、
  getter/setter顺序、fallback重复读取、写入值身份和异常身份。最初
  无else的样本未复现；最终最小样本加入真实else写入后，冻结旧工具
  四模式均复现相同缺失表达式拒绝，详见for-in-lazy-before.json。
- 只增加构造器映射时Utils仍在TreeFlow placement拒绝；独立验证接入
  后才完整成功。首次编译新增纯操作检查缺少value_edits.h，补齐后
  最终构建通过。专项1/1（1.626s），for-in plan/evaluation/emission/
  events/tree原生5/5（14.32s），固定编译27/27（59.862s）通过。
- 证据build/review/codex-big-object-accessors/for-in-lazy-final-build.log、
  for-in-lazy-final-compiled.log、for-in-lazy-native.log、for-in-lazy-fixed.log、
  for-in-lazy-before.json、for-in-lazy-utils-final/manifest.json及
  for-in-lazy-batch/comparison.json。旧阶段探测日志不是最终验收结果。
  未恢复全量big/RSS/暂停语料；无Ark/device执行证明。
- 下一步继续Decorators外部绑定默认参数和LazyArray晚phi数组展开。

## Rollbacker分阶段访问器恢复（2026-11-14）

- 定向实体4382847现在source_status=0/source_complete=true，第二批由
  8/12提升为9/12；原八份源码逐字节不变，其余三份拒绝不变。输出为
  class-prototype-phase-batch下的Rollbacker.ets，保持真实导入、访问器、
  静态字段及async方法。没有Ark/device运行证明，不能外推全量big完成。
- 拒绝定位：类创建PC33后的prototype读取PC48未归属，导致PC62方法
  创建的效果前驱检查失败。ProjectClassDefinitions原本只在normal图上
  调用已支持phased copy-root的共同prototype分析；解除该域限制后，
  原始支配/效果链以及源码prototype键验证仍独立执行。
- O0还保留读取值的纯复制，原first_use检查将复制误判为观察。现在候选
  使用既有完整使用census：沿纯复制核对真实消费者，早期观察拒绝，
  后期活值保留。没有新增opcode布局、相邻、固定分支或样例名条件。
- phased_static_accessors四份固定ABC（default/O0及API12两模式）全部
  必须成功，每份10项独立Node检查覆盖getter/setter、字段描述符、
  prototype、自引用而非动态receiver，以及新类对象独立性。
  以3ddadad7投影实现覆盖链接的对照中default/O0均拒绝；仅去掉normal
  限制时default成功、O0仍拒绝。此为单实现覆盖比较，不是完整旧版构建。
- 专项1/1（0.977s），class_initializers/class_prototype原生2/2（3.10s，
  含已有逃逸、效果屏障、错误键、复制/分块与规模/预算检查），固定编译
  26/26（60.329s）。临时诊断均撤回，最终工具已重建；未恢复全量big、
  RSS或暂停语料。
- 证据build/review/codex-big-object-accessors/class-flow-gap.log、
  class-prototype-baselines/comparison.json与evidence.json、
  class-prototype-final-build.log、class-prototype-phase-native.log、
  class-prototype-phase-final-compiled.log、class-prototype-phase-fixed.log、
  class-prototype-phase-batch/comparison.json。
- 剩余定向记录：Decorators的外部绑定默认参数，LazyArray的晚phi数组
  展开执行位置，以及Utils的条件表达式拥有权。整个big目标仍进行中。

## 静态初始化器纯数据缓冲对象（2026-11-14）

- ClassSelfOrder的私有receiver备用路线现在通过共享ReadObjectBuffer的
  data-only模式验证对象内容。FamilyReader为每个真实initializer传递
  同文件/同方法常量上下文，存储预留一次并计入预算；缺失上下文、错误
  方法、方法/访问器项仍拒绝。原Closed输入、receiver私有性、效果/异常
  以及类安装顺序证明全部保留。失败的Closed字段尝试成本先计入预算，
  buffer工作及存储逐个累计，未以结构识别代替语义证明。
- 新static_data_initializer普通/用户try分阶段各default/O0四份固定ABC
  必须完整输出，Node检查每份11项字段值、键序、描述符、self身份以及
  每次创建的类/对象独立性。修复前最小样本method525为观察拒绝。
  含buffer方法的Held反例仍精确拒绝ClassSelfOrderError::kObservation，
  若未来恢复成功则必须通过其源码差分；不将该拒绝计作成功恢复。
- class_self_data_buffer_test验证缺失常量、错误方法、精确/少一工作预算；
  environment_cleanup和共享object_buffer（含200/201/400/800规模及预算）
  共3/3通过（1.19s）。固定编译25/25通过（60.344s）。首次原生测试构建
  缺失MethodConstants完整定义include，补齐后最终构建及上述检查通过。
- 第二批定向仍8/12，八份源码逐字节不变。Rollbacker实体4382847的拒绝
  从ClassSelfOrderError:2推进为ClassInitializerError:1(kFlow)，位置仍为
  创建方法4383043/PC33；其余三份拒绝不变。没有新增big完整记录，未
  恢复全量big/RSS/暂停语料，也无Ark/device执行证明。
- 证据build/review/codex-big-object-accessors/static-data-final-build.log、
  static-data-recheck-build.log、static-data-native.log、static-data-fixed.log、
  static-data-batch/comparison.json及static-data-self-before/manifest.json。
  下一步定位class_initializer_projection的真实安装/访问器流义务。
- 顺路发现既有性能风险：PhasedSelfOrder按每个store对calls做find_if，
  却只按bit_width计工作；多类时可能二次扫描。本提交没有扩大该循环，
  后续应改为共同索引并补几何规模/预算检查。

## 条件展开的执行位置对照（2026-11-14）

- conditional_spread_operand新增early.js和四份固定编译ABC，条件值先于
  数组分配；四者必须成功输出源码并通过同一528场景差分，没有允许拒绝。
  原晚phi四模式继续保持具体拒绝，未计作恢复。模型增加两个提前读取
  合流值的mutant，共六个；两种排列验证的是相同可观察行为。
- 临时诊断放行晚phi并跳过原效果前后继，生成了[...void 0]和位于其后的
  条件调用，独立差分立即失败。诊断已完整恢复，abc_structure重新构建；
  必须证明源码执行位置，只有操作数身份或结构步骤顺序不足以发布。
- 专项1/1（0.649s）；固定编译24/24（59.331s）。本轮未改生产语义，
  未重跑big定向批次、全量/RSS或暂停语料；最近定向结果仍为8/12。
  证据build/review/codex-big-object-accessors/conditional-spread-placement.log、
  conditional-spread-placement-fixed.log、array-conditional-probe-oracle.log。
  probe输出仅为被拒绝的诊断反例，不是验收产物。
- 后续另一独立缺口：Rollbacker创建方法4383043/PC33的静态初始化器
  4383290在PC6创建仅含布尔值的BufferedObject。ClassSelfOrder的备用
  私有receiver路线将全部BufferedObject当作潜在闭包而拒绝；需要从
  同文件MethodConstants读取并验证无方法的buffer，不能直接删去闭包
  屏障。当前ClassInitializerFunction只含context/function，尚无此证据。
  原始指令证据rollbacker-instructions.jsonl、rollbacker-initializer.jsonl；
  此处是下一步定位，不是已完成的源码恢复。

## 数组结构步骤先于右值证明（2026-11-14）

- BuildExecutionAnchorOrder复用共同EffectOrder控制流算法，仅返回所选
  事件的结构next索引，类型独立于语言效果证明。数组先发现存储/游标
  方程，再建立RHS嵌套并逐项验证全部效果、guard、异常状态及逃逸。
  中间回调被结构阶段忽略，不代表可擦除或可重排；完整证明仍会拒绝。
- 这是接入晚phi条件证明的阶段拆分，不是允许晚phi作为提前可用值。
  conditional_spread_operand四模式仍保持原拒绝；LazyArray未恢复。
  第二批12个定向结果不变（8/12），八份源码逐字节相同、四项拒绝不变。
- 新结构索引覆盖带回调两臂汇合、正常旁路及闭环；数组完整验证保留
  未归属回调、交换RHS、重复消费、捕获及逃逸反例。缺失length键证据
  现先报kCursor，测试按具体先行义务更新，不放宽为任意错误。
  200/201/400/800分块组工作84713/85136/169313/338513；检查精确/少一
  work/bytes。没有逐数组图扫描，额外全图结构分析计入预算。
- array_initialization_test通过1/1（1.31s），literal_plan_test通过
  （0.84s），固定编译24/24（57.403s）。扩展phased_literal_test在499行
  的选择数量断言失败；用提交前80871239的effect_order/array_initialization
  实现覆盖链接，复现相同SIGABRT/行号，不能宣称该扩展检查通过。
- 证据build/review/codex-big-object-accessors/array-order-final-native.log、
  array-order-related-native.log、array-order-baseline/evidence.json与result.log、
  array-order-compiled.log、array-order-batch/comparison.json。未恢复全量big、
  RSS或暂停语料。仍需将共同条件区域证明接到本阶段的数组步骤上。

## LazyArray晚合流展开的复现与边界（2026-11-14）

- 当前目标实体4380458/方法4381330仍拒绝ArrayInitializationError::kOperand。
  临时只读诊断定位到数组allocation op11/PC27的输入value8，定义为phi；
  ArrayInitialization::Operands要求晚于分配的输入有OpResult/eager树，
  在效果顺序验证之前拒绝。不是已证明错误的opcode或寄存器特例。
  临时诊断代码已撤回，abc_structure已重建为正常生产代码。
- 新conditional_spread_operand源码/ABC对直接复现晚phi展开，并增加
  选中分支回调、前缀和尾部回调。default/O0为ABC24，API12 default/O0
  为12.0.2；四者都复现同一typed拒绝，编译器及源码/ABC SHA固定。
- 独立Node模型手动驱动迭代器协议，528个场景覆盖undefined-only默认、
  null/非可迭代、空洞数组、Unicode、iterator/next/done/value getter、
  receiver、分支惰性、尾部顺序及异常身份；四个mutant均被识别。
  当前decompiled=false，只是source oracle及明确拒绝回归，不是恢复完成。
- 下一步需要组合共同条件区域/值可用性与数组初始化证明：当前数组证明
  早于BuildPhaseSelectionOperands/ComposePhaseExpressions，不能把晚phi
  谎称为allocation处已可用，也不能用eager两臂或忽略分支效果绕过。
  详见tests/fixtures/isa/conditional_spread_operand/README.md。
- 新专项1/1（0.180s），固定编译回归24/24（55.965s）通过；其中新专项
  当前验证source oracle和四份拒绝记录，成功恢复后自动要求源码差分。
- 证据build/review/codex-big-object-accessors/lazyarray-diagnostic2.log、
  conditional-spread-baseline.json、conditional-spread-compiled.log及
  conditional-spread-fixed.log。未恢复全量big/RSS/暂停语料，定向8/12
  仍是上一轮结果，本轮生产语义没有改变。

## 对象安装完成对应与ThemeManager源码（2026-11-14）

- 原操作数阶段的统一拒绝已替换为组合证明：保留全部属性清单，
  RecoveryFlow映射整组首动作Before/末动作Commit及共同异常上下文，
  效果/异常共同细化后强制重验必达顺序和精确端口。候选映射不等于
  完成证明；回调、缺失动作、上下文/端口变化都会拒绝。原始私有身份、
  效果链、方法绑定以及描述符事件重放仍独立且重新验证。
- buffered_object_accessors default/O0都生成完整源码，分别通过Node语法
  检查和80个独立差分用例、4个语义mutant检测。manifest将expected_refusal
  改为prior_refusal，今后必须成功；不是仅接受原拒绝的绿色测试。
- big.abc第二批12个定向记录由7/12变为8/12。ThemeManager实体4375799
  的80个方法记录现在source_status=0/source_complete=true。原七份源码
  逐字节相同，四个拒绝及其详细原因不变。ThemeManager没有Ark/device
  运行证明；不将定向源码完成外推为整个big.abc完成。全量/RSS/暂停语料
  未恢复。
- 原生相关4/4（3.45s）；固定编译23/23（55.438s）；最终诊断工具
  重建后的访问器专项1/1（0.784s）。首/末端口测试包括配对、交错、
  错误早完成、变成可观察动作、缺失映射，200/201/400/800附加映射+
  核对工作400/402/800/1600，零额外分配、精确/少一工作预算。
- 扩大原生检查时发现object_forest_scale_test假定200项编译产物必有
  配对安装，实际本次编译为分开安装；将非相邻配对索引检查移为每次
  必跑的独立原生夹具，不依赖编译器分组。完整规模/预算检查随后通过。
- 证据build/review/codex-big-object-accessors/installation-completion-success.json、
  installation-completion-batch/comparison.json、installation-completion-compiled.log、
  installation-completion-final-related-native.log、installation-completion-final-accessors.log。
  早期completion-probe-*只为未验证诊断构建，不是最终验收产物。

## 访问器占位对象的闭包写域（2026-11-14）

- FamilyWrites按锁定运行时NewAccessorData的空getter/setter语义核对闭包
  屏障：占位项不隐藏闭包，单独计入descriptor_objects；METHOD项仍逐个
  消耗子闭包边，显式getter/setter创建继续独立验证捕获。非锁定profile
  不获此证明。保持原有一次线性扫描，不新增按对象/变量遍历图。
- 原生隔离检查接受空占位项、拒绝缺失METHOD子边，并保持原有未知写域/
  缺失屏障反例。改动的借用常量只用于写域测试，不作可发布源码证据。
- 之前临时移除操作数发布关卡的局部探测在FamilyWriteError::kCoverage
  停止，没有可执行源码；探测改动已撤回，当前abc_structure已重建并保留
  原发布关卡。本次没有移除安装完成/异常对应要求，也没有新增完整记录。
- class_tree_context_test通过1/1（0.67s）；固定编译23/23（60.026s），
  最终abc_semantic重建后的访问器专项1/1（0.694s）。没有恢复全量big、
  RSS或暂停语料；此前targeted第二批7/12仍为历史结果，本轮未重跑该批。
- 证据build/review/codex-big-object-accessors/descriptor-write-native.log、
  descriptor-write-compiled.log、descriptor-write-final-accessors.log、
  descriptor-write-build.log。运行时依据见../../reference/object-accessors.md。

## 属性动作间的必达顺序（2026-11-14）

- 新AnalyzeFlowNextAnchors用逆向拓扑依赖消去求当前图所有路径的首锚点，
  纯分支汇合可通过；终止旁路、不同效果出口和可能无限的透明循环不给
  证明。全部现有边参与，异常/谓词可执行性仍由共同流细化决定。
- 安装解析复用SourceEffects::Ordering和读写、scope/loop unit重置事实，
  以一次图分析及属性前缀计数验证交错组的动作间路径。被跨越的属性定义
  动作自身若可观察也拒绝；不只检查动作之间的空隙。流细化后重新求证。
- 新object_installation_ordered只证明正常属性完成后必到下一属性动作且
  期间无额外可观察效果；不合并original_actions，不断言中间异常已成功，
  对象身份和原安装的异常/完成对应仍独立。ThemeManager仍在更早发布关卡，
  不能把原生路径模型测试当成该记录已经通过新阶段。
- 菱形图200/201/400/800锚点工作9812/9861/19612/39212；完整端口/顺序
  校验22817/22931/45617/91217，均检查几何增长、精确/少一bytes/work。
  反例覆盖回调、读、scope重置、旁路、异常边和循环，接受纯分支及交错组。
- 固定编译23/23（57.705s）；最终观察检查及去重后补跑原生与两个对象/
  前置更新编译测试，原生2/2（3.87s）、编译2/2（1.021s）。
  targeted第二批保持7/12，七份源码
  逐字节不变，五项拒绝不变。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/installation-order-checked-native.log、
  installation-order-final-compiled.log、installation-order-targeted-compiled.log、
  installation-order-batch/comparison.json；算法及复杂度见../algorithms.md。

## 对象安装的当前恢复流端口（2026-11-14）

- 新ResolveObjectInstallationActions在每次RecoveryFlow重建中重新解析
  原安装清单，核对每个属性的当前定义动作、值完成点、下一key/value入口
  或对象完成点，以及与所属aggregate一致的异常上下文。任一端口缺失、
  被交换或上下文改变都会撤销整组结果；旧缓存先清空。
- 当前结果仅是每组的异常上下文一致性，不写original_actions，不合并
  Before/Commit，不借此省略中间动作。下一步仍需共同执行次数/效果顺序
  证明。ThemeManager在更早发布关卡拒绝，因此本轮不能声称它已经执行
  或通过新的恢复流阶段。
- 原生端口模型覆盖缺失动作、交换动作、错误normal、finalizer变化、
  prototype替换、修复后重新证明和配对动作交错；精确/少一bytes/work，
  200/201/400/800工作量1202/1208/2402/4802。
- 构建通过，恢复流与对象原生4/4（5.13s）；交错属性测试完善后单项
  重跑1/1（0.79s）。固定编译23/23（59.047s）。
  targeted第二批仍7/12，七份源码逐字节不变、五项拒绝不变。
  全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/installation-flow-{build,
  native,compiled}.log、installation-flow-final-native.log、
  installation-flow-batch/comparison.json。

## 对象安装动作清单（2026-11-14）

- 新IndexObjectInstallationPorts以ExprId反向索引实际属性，逐项核对每次
  原安装的方法、allocation归属、创建/安装origin、属性种类和唯一消费。
  原始流暂存完整PropertyId清单及每个安装的范围，按源码顺序排列；
  不再只有代表属性可供后续完成端口适配使用。
- 原生default/O0及规模测试2/2（1.46s），覆盖精确动作数、缺失方法
  映射、错误种类/来源、资源边界。200规模额外把配对getter/setter
  分开插入另一键的属性，清单仍通过且保留非相邻动作。新增工作量
  200/201/400/800为4001/4021/8001/16001，单独检查几何增长率。
- 构建通过，固定编译测试23/23（58.722s）。
- 该清单只证明操作数来源。RecoveryFlow尚未消费它来建立真实Before/
  Commit及异常边界，发布关卡保持；不把首属性代表当成完整安装完成。
  targeted第二批仍7/12，七份源码逐字节不变、五项拒绝不变。
  全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/installation-ports-build.log、
  installation-ports-native.log、installation-ports-compiled.log、
  installation-ports-batch/comparison.json。

## 对象方法操作数消费（2026-11-14）

- 操作数验证以creation/ordinal索引消费函数绑定，seen清单验证恰好一次；
  对象投影方法核对实际child/capture，并保留原方法到源码表达式的
  intrinsic/result对应。缓冲方法通过排序child索引找回原ordinal，
  不把新属性位置当成原缓冲序号，不做逐属性全函数扫描。
- 描述符对象采用已验证的显式属性常量路径；普通对象/数组继续原路径。
  发布关卡移至CopyInputs之后，当前对象能够完成其余操作数检查。
  仍缺安装操作到源码属性动作的完成端口：一个paired getter/setter
  安装对应两个定义动作，不能把第一个属性代表当作完整效果/异常证明。
- 构建通过；原生4/4（2.25s）、固定编译23/23（59.445s）。旧
  FreshAggregates快照断言在本轮修改前重建也失败，原因是赋值结果可
  直接返回；测试现核对分配唯一性及结果身份，不限制临时变量布局。
- targeted第二批保持7/12，七份源码逐字节不变，五项拒绝不变。
  ThemeManager仍在TreeSemanticError5/obligation10安装发布关卡；
  全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/member-operands-final-native.log、
  member-operands-compiled.log、member-operands-batch/comparison.json；
  member-operands-baseline-native.log保留旧断言的基线复现。

## 对象属性常量对应（2026-11-14）

- 新VerifyObjectPropertyConstants在operand发布关卡前独立核对实际树属性：
  同revision/site清单、描述符事件重放、键名内容、缓冲ordinal、literal值、
  原方法表达式映射、缓冲方法child/capture及每个对象属性完整消费。
  复用TreeFlow的方法身份/安装来源证明；不信任forest初始化映射。
- 每allocation一个cursor，方法绑定二分索引；不按样例/PC/相邻布局分派。
  原生测试覆盖有效NameId的错误文字、错误literal值、属性值替换、资源
  边界及另一种经描述符重放证明的跨键顺序，后者不要求默认唯一排列。
- 构建通过，原生2/2（1.08s），固定编译23/23（57.008s）。新增常量校验
  200/201/400/800工作量15972/16054/32372/65172，单独检查增长率。
  targeted第二批保持7/12，七份源码逐字节不变、五项拒绝不变。
- ThemeManager通过该新增校验，仍在保留的TreeSemanticError5/obligation10
  发布关卡。原始安装事件与源码属性的效果、异常和捕获作用域对应仍需
  完成，不能以常量对应替代它们。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/property-constants-native.log、
  constants-compiled.log、property-constants-batch/comparison.json。

## 赋值结果的一般操作数组合（2026-11-14）

- AssignmentValues取消“消费者必须是调用参数”的限制，以共同
  DescribeEvaluation/CheckEvaluationUse核对普通语言操作数。仍要求同一
  SSA值恰好一次写入及一次消费，并由fresh schedule独立证明执行/效果/
  异常顺序；没有增加opcode序列、同块或邻接条件。
- 原生增加加法右操作数成功、外部调用阻断以及篡改映射拒绝。已有
  copy/block/phi/catch、200/201/400/800和资源边界测试继续通过。
  assignment_values_test 1/1（0.69s）；abc_structure/abc_semantic构建通过；
  固定编译样例23/23（57.798s）。
- 更正上轮证据解读：23/23测试允许“精确拒绝或成功源码差分”，不能据此
  断定拒绝未变。四个profile实际已经全部完整输出，并各通过108场景、
  8项变异检查（decompiled:true）；manifest将旧拒绝归档为prior_refusal，
  现在四个回归必须成功；收紧后固定编译测试23/23（56.775s）。
  未宣称Ark执行等价。
- targeted第二批仍7/12完整，七份源码逐字节不变，其他四项拒绝不变；
  ThemeManager已越过PC324调用阻塞，到达对象访问器operand发布关卡：
  FunctionTreeError9/TreeSemanticError5/obligation10。下一步完成该独立
  键/值、buffer ordinal、异常及效果对应。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/prefix-success.json、
  prefix-success-{default,O0,api12,api12-O0}/、prefix-assignment-batch/comparison.json、
  prefix-required-compiled.log及prefix-clean-build.log。临时跟踪代码已移除。

## ThemeManager捕获变量前置更新定位（2026-11-14）

- PC324调用拒绝已缩小为独立问题：成员callee读取后，捕获lexical变量
  前置INC、guard/store与字符串参数组合使callee留在EffectSnapshot。
  最小paired样例无需对象访问器即可复现相同CallReferenceError::kNotInline。
  因此不能把该拒绝当成访问器operand对应已失败的证据，也不能放宽调用
  身份/顺序检查来绕过它。
- 新captured_prefix_arguments保留default/O0的ABC24及API12的ABC12.0.2，
  固定编译器、源码/ABC哈希和精确拒绝。独立Node oracle 108场景、8个
  方向/语义变异检查通过，涵盖getter/valueOf修改捕获值、异常、BigInt、
  Number与receiver。该结果是source oracle，不是ABC执行或成功反编译。
- 固定编译样例23/23（54.296s）通过，包含四个新profile的精确拒绝。
- 现有CellPostfixAt只覆盖后置旧值；下一步以共同cell reference、def-use、
  初始化与效果模型恢复前置新值和commit，不增加样例opcode序列模式。
  详见[captured-prefix-updates.md](captured-prefix-updates.md)。本轮未改生产
  代码，未声称新增完整记录；全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/prefix-compiled.log、
  prefix-default/O0/api12/api12-O0/及call324-instructions.json。

## 对象成员TreeFlow位置对应（2026-11-14）

- 新IndexObjectMemberPlacements从实际FunctionExpr child身份回查原始
  方法创建，再核对安装属性来源、种类、allocation归属及捕获符号。
  不信任forest initializer表，不要求origin唯一或配对访问器相邻。
  原PC锚点仍由控制流验证，额外记录各方法ExprId及安装属性代表位置。
- TreeFlow把描述符对象的显式属性与旧primitive buffer前缀分别计数。
  default/O0已越过TreeFlow，当前到达保留的operand发布拒绝：
  FunctionTreeError9/TreeSemanticError::kUnsupportedOperation(5)，
  obligation10；描述符键/值、buffer ordinal、异常与效果顺序仍未完成。
- abc_structure/abc_semantic/object_forest_test构建通过；原生3/3（1.89s），
  含错误属性种类、child身份、创建来源、捕获符号及精确/少一bytes/work。
  placement 200/201/400/800 work为19107/19205/38995/79571；规模脚本
  分别检查forest与placement指标，未拿forest计数代替新增校验的规模证据。
- 固定编译样例22/22（57.280s）通过。第二批big仍7/12，七份源码
  逐字节不变，五项拒绝不变。全量big/RSS及暂停语料未恢复。下一步是
  独立operand与original/recovered效果对应，不能因位置对应成立而直接
  解除发布关卡。ThemeManager的PC324接收者调用阻塞仍需处理。
- 证据build/review/codex-big-object-accessors/flow-build.log、flow-native.log、
  flow-scaling.log、flow-compiled.log、flow-default/、flow-O0/及
  flow-batch/comparison.json。

## 对象访问器表达式树接入（2026-11-14）

- ResolvedSyntax批量拥有描述符键NameId，借用同revision计划；forest
  重验事件顺序、键名、求值inventory，按allocation/安装position索引
  构建原生method/getter/setter属性。真实FunctionBinding及捕获映射
  复用原创建路径，operations保留原方法ExprId；不把空seed变成普通值。
- 原forest的一概拒绝改为描述符支持的草稿构造。原始/源码operand发布
  关卡仍保留；buffer prefix为0，明确不能套用旧primitive前缀证明。
  default/O0样例已越过forest，当前拒绝TreeFlowError::kPlacement
  （FunctionTreeError9/TreeSemanticError0/TreeFlowError4/obligation10）。
- abc_structure/abc_semantic/相关原生目标构建通过。定向4/4（2.89s），
  直接检查真实样例的属性键/种类、子方法身份、原始操作ExprId及捕获符号，
  缺计划/错误键/改事件顺序拒绝。forest 200/201/400/800 work为
  1413371/1420433/2826348/5653901，几何增长通过。
- 固定编译样例22/22（56.574s）通过；default/O0严格记录新的placement
  拒绝，保留此前forest拒绝证据，未放宽为任意失败。
- 第二批big仍7/12，七份源码逐字节不变，另四项拒绝不变。ThemeManager
  method4377434已越过forest入口，当前暴露PC324的CallPlanError4 /
  CallReferenceError1（call113/property92，root temporary1）；尚未构建
  完整ThemeManager源码。接下来完成TreeFlow对象成员位置对应，并处理
  此真实接收者调用阻塞。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/forest-build.log、
  forest-native.log、forest-scaling.log、forest-compiled-final.log、
  forest-default/、forest-O0/及forest-batch/comparison.json。

## 描述符到源码属性事件顺序（2026-11-14）

- ObjectPropertyOrder以原始event ID表达源码候选顺序，将空accessor seed
  的首键位置对应到同键第一个具体定义；不虚构普通值或访问器，不丢弃
  被覆盖的方法事件。实际ReadObjectDescriptors已生成该顺序，diagnostic
  和default/O0编译样例检查具体event映射。
- VerifyObjectPropertyOrder独立重放，验证具体事件恰好一次、同键更新
  顺序、首次键序、allocation分组与最终描述符；允许不同的等价跨键顺序。
  空seed重置data且移除后改变最终描述符的反例拒绝。O(E+P)，临时与结果
  容量计入预算，builder含验证scratch，无逐属性图遍历。
- abc_structure/abc_semantic/相关原生目标构建通过。原生3/3（1.52s），
  覆盖漏掉被覆盖getter、重复事件、键序/更新序/对象归属变化、空seed冒充
  源码值、篡改最终描述符、精确/少一预算。200/201/400/800的排序work
  为3200/3216/6400/12800。
- 固定编译样例22/22（57.573s）通过，含实际default/O0事件顺序断言。
- 第二批big仍7/12，七份源码及五项拒绝全部不变，无新增完整记录。
  此层仅完成描述符与事件对应，未授权移动函数创建：下一步接入forest
  属性节点、buffer前缀映射及原始/恢复图的创建、捕获、异常和效果校验。
  forest/operand发布关卡仍保留。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/property-order-build.log、
  property-order-native.log、property-order-scaling.log、
  property-order-compiled.log、property-order-default/O0-448/476.json及
  property-order-batch/comparison.json。

## 对象安装后的名称与签名上下文（2026-11-14）

- 新ResolveObjectMembers批量重验对象投影、唯一pool键、原始方法
  occurrence及元数据/frame，记录typed安装证据。family按creation索引
  一次消费并复用预算；syntax/family核对安装后的推断名称，捕获与super
  义务保持独立。按锁定NameGetter规则，非空名加get/set前缀，空名保持
  空；未新增类专属键、布局或setter length准入条件。
- abc_structure/abc_semantic/新原生目标构建通过。定向原生2/2（1.07s），
  包含错误键名/签名/安装顺序、精确/少一work及不足bytes拒绝。
  200/201/400/800 work为165762/167352/333650/671026。bytes报告为
  累计计入的存储，底层元数据读取还需临时预算，未宣称此数是最小可运行
  bytes阈值或实测RSS；全量big/RSS及暂停语料未恢复。
- 修复compiled_sources测试入口：此前family断言落在另一测试中未执行。
  实际default/O0的create/replace均4成员、3安装、7事件、4属性，每个
  子方法捕获1单元；replace首个被覆盖getter已被编译器消除。更正先前
  4/5成员、7/8事件的证据描述；覆盖事件保留仍由原生构造测试证明。
- 修复入口后的固定编译样例22/22（56.589s）通过。
- 第二批big仍7/12，七份源码逐字节不变，五项拒绝不变。ThemeManager
  仍在FunctionTreeError1/ExpressionError4，尚无新增完整记录。下一步
  是将描述符事件接入源码属性及original/recovered flow对应，证明创建、
  捕获、安装和键顺序；上下文准备不代替源码验收。
- 证据build/review/codex-big-object-accessors/contexts-build.log、
  contexts-test-build.log、contexts-native-final.log、contexts-scaling.log、
  contexts-compiled-final.log及contexts-batch/comparison.json。

## 描述符更新事件保留（2026-11-14）

- ObjectDescriptorState同时保留最终属性与全部buffer/install事件，包含
  后续被覆盖的getter/setter。ObjectDescriptorId索引最终插入顺序的
  属性arena，事件不重复复制键名。按allocation/typed position排序，
  批量重映射索引；临时/保留arena容量均计入预算，保持O(U log U)。
- abc_structure/abc_semantic及相关原生目标构建通过；原生2/2（1.98s），
  固定编译样例22/22（56.701s）。覆盖明确的旧getter保留、输入倒序、
  同名键、多对象、空输入及work/bytes精确/少一预算。200/400/800
  work53407/126382/271976，200/201与几何增长检查通过。
- 更正：当时family断言放错测试入口，7/8事件预期未执行；本轮安装
  上下文测试已修复入口，实测两者均7事件、3子方法。第二批big仍
  7/12，七份源码与五项拒绝全部
  不变，无新增完整记录。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/events-build.log、
  events-native.log、events-scaling.log、events-compiled.log及
  events-batch/comparison.json。下一步将事件映射为源码属性，并证明
  原始创建/捕获/覆盖安装及安装后的accessor kind/name对应；最终
  描述符相同不能单独授权丢弃方法或将占位替换成普通值。

## 对象成员求值调度接入（2026-11-14）

- kMemberProjection沿用旧class projection的序列化ordinal。类与对象
  inventory分别重验后合并owner索引，交叠即拒绝，不共享类private-cell/
  prototype例外。普通使用计数、literal/logical与调度消费合并索引；
  没有对象成员时复用原class索引，不增加第二份索引分配。
- 对象FunctionBindings及captures仍按原creation保留并计数，不能因
  投影而变成普通函数表达式。normal/phased family传入实际object sites；
  forest/operand对应仍明确拒绝，等待descriptor-backed源码及事件对应。
- abc_structure/abc_semantic/class_initializers构建通过；原生4/4
  （3.40s），含混合class/object、绑定缺失、site/owner/placement篡改、
  域冲突和验证work精确/少一预算；固定编译样例22/22（56.650s）。
  单getter 200/400/800求值work604006/1206206/2410606；
  split为705268/1408468/2814868，200/201及几何增长检查通过。
- 真实default/O0与ThemeManager均越过求值规划，当前拒绝
  FunctionTreeError::1 / ExpressionError::kUnsupportedOperation；
  ThemeManager method4377434。第二批big仍7/12，七份源码逐字节不变，
  另四项拒绝不变，无新增完整记录。全量big/RSS及暂停语料未恢复。
- 证据build/review/codex-big-object-accessors/evaluation-build.log、
  evaluation-native-final.log、evaluation-ctest-details.log、
  evaluation-scaling.log、evaluation-compiled.log、evaluation-default/、
  evaluation-O0/及evaluation-batch/comparison.json。下一步须完成
  descriptor属性、方法occurrence/捕获、覆盖安装及source/barrier对应。

## 对象访问器原生源码表示（2026-11-14）

- ObjectPropertyKind区分data/method/getter/setter。访问器打印要求同步
  非generator方法、正确get/set运行时名前缀、getter零参数、setter
  一个非rest参数；setter默认参数可打印，不沿用成员发现层length限制。
  Structure显式约束当前静态键表示；普通数据写入对应检查要求kData，
  buffer普通方法要求kMethod，语法支持不授予ABC访问器恢复资格。
- abc_structure/abc_semantic及相关原生目标构建通过。
  新syntax-only family及Node检查20种输出（十种键×普通/默认setter），
  覆盖名称、length、描述符、不可构造、新函数身份和__proto__原型；
  错误名称/参数/async/generator/属性形式拒绝。定向6/6（2.17s），含
  既有object methods、literal plan、iter result与try tree；固定编译
  样例22/22（68.707s）通过。不是ABC/capture对应证明。
- 证据build/review/codex-big-object-accessors/syntax-tests.log、
  syntax-ctest-details.log、syntax-compiled.log及syntax-*-build.log。
  第二批big复验7/12，七份源码及五项拒绝均与constants-batch一致，
  见syntax-batch/comparison.json。无新增完整记录。
  下一步仍需接入对象安装projection、方法求值和descriptor/source对应；
  default/O0真实访问器样例维持EvaluationShapeError::0拒绝。
  全量big/RSS及暂停语料未恢复。

## 对象常量的访问器类型保留（2026-11-14）

- ConstantPropertyValue区分TreeLiteral、BufferedMethodConstant和
  BufferedAccessorConstant；方法不再携带伪NullLiteral。常量解析读取
  descriptors，缓存只保留buffer值类别，不混入allocation相关方法身份。
  Forest、operand验证与staged names显式拒绝将访问器作为数据值。
- abc_structure/abc_semantic及相关原生目标构建通过；原生4/4（1.33s），
  固定编译样例22/22（55.919s）。200/201/400/800访问器常量可解析，
  源码树仍拒绝；staged names有primitive/method正对照。default/O0
  当前精确拒绝为EvaluationError::2 / EvaluationShapeError::0。
- 第二批big复验仍7/12，原七份源码逐字节不变；ThemeManager推进至
  method4377434 pc25的EvaluationShapeError::0。其余四项拒绝不变。
  尚无新增完整记录；下一步须接入对象安装projection与方法求值及
  source/barrier对应，不能将占位打印为属性值。
- 证据build/review/codex-big-object-accessors/constants-native.log、
  constants-compiled.log、constants-default/、constants-O0/、
  constants-batch/manifest.json及comparison.json。全量big/RSS未恢复。

## 对象访问器family与捕获绑定接入（2026-11-14）

- FileFamilyMember按需缓存ObjectDescriptorPlan并检查graph revision。
  Accessor buffer须匹配计划allocation，普通流DEFINEMETHOD须有对象
  projection归属才进入kMethodBody；保留实际occurrence/capture绑定与
  未解决super-home拒绝。FamilyWrites尚无源码/barrier证明，显式拒绝
  将Accessor计作primitive；diagnostic输出单独报告accessor及plan数。
- CaptureEvaluation移除不属于单元映射职责的DescribeEvaluation门槛。
  VerifyCaptureCells仍新鲜核对实际creation/home元数据；新增原生方法
  捕获映射通过，错误home与少一预算拒绝，逃逸方法仍不能进入普通
  EvaluationPlan。此变化不授予方法的普通function表达式语义。
- abc_structure/abc_semantic及相关测试构建通过，原生4/4（3.02s），
  固定编译样例22/22（56.072s）。更正：当时family断言未执行，
  4/5成员与3/4安装不是实测证据；现已修复入口，均4成员、3安装、
  4属性。该阶段当前拒绝更新为
  TreeConstantError::3并保留先前buffer拒绝。git diff --check通过。
- 第二批big复验7/12，原七份完整源码逐字节不变。ThemeManager越过
  buffer解析与捕获阶段，当前报TreeConstantError::kObjectLiteral，
  method4376724；无新增完整记录。证据build/review/codex-big-object-accessors/
  family-native.log、family-compiled.log、family-inspect-default.json、
  family-capture-default/、family-capture-O0/、family-batch/comparison.json。
  下一步需将descriptor plan接入常量/对象属性/方法表达式及源码对应。
  全量big/RSS及暂停语料未恢复。

## 对象描述符文件/值图适配（2026-11-14）

- 新ReadObjectDescriptors批量发现/重验对象成员及私有安装区间，按唯一
  pool key解码一次，读取真实buffer并合并typed更新；保留revision、
  buffer、sites与projection。不同pool索引同名属性合并，未解决的
  空访问器占位及非pinned profile拒绝。没有候选安装的对象不在计划内。
- abc_structure/原生构建通过，object_buffer/object_descriptors原生
  2/2通过（1.01s）；访问器固定样例1/1（0.647s，仍为精确拒绝及源码
  模型）。覆盖data转accessor、交替覆盖、同名pool别名、错误键、逃逸、
  profile与work/bytes精确/少一预算。200/400/800安装work97122/
  193722/386922，几何检查通过；git diff --check通过。
- 隔离adapter-probe在真实default/O0图中得到3 sites/1 object/4
  properties；ThemeManager方法4377434得到6 sites/2 objects/69
  properties，work23974。诊断仅调用适配器，未改变正常buffer拒绝。
  ThemeManager仍在pc9 ObjectBufferError::kValue，无新增完整big记录。
- 证据build/review/codex-big-object-accessors/adapter-tests.log、
  adapter-native.log、adapter-fixture.log、adapter-default.log、
  adapter-O0.log、adapter-theme.log及对应manifest。后续应每method缓存
  一份结果，接入family准备及源码对应，不能逐buffer重复全图分析。
  全量big/RSS及暂停语料未恢复。

## 对象描述符值的批量合并（2026-11-14）

- 新FoldObjectDescriptors接收typed buffer seed/installation update，
  按allocation与解码键文本归组、按buffer序号/effect位置排序，保留
  首次定义位置。替换getter保留setter，数据/普通方法覆盖清空访问器对；
  之后安装访问器不会复活旧另一半。空seed保留未解决占位，不生成函数。
- 合并器只是值状态计算，非恢复证明；调用者仍须验证真实buffer/键、
  属性attributes、完整事件及其执行顺序、私有构造和源码对应。无分量
  installation不在当前输入契约，不能把它假设成访问器no-op。相同
  allocation的重复定义位置拒绝；按批量排序计费，无逐属性图遍历。
- abc_structure/新增原生构建通过；object_descriptors_test 1/1通过
  （0.48s），访问器固定样例1/1通过（0.696s，仍为默认/O0精确拒绝与
  源码模型验证）。覆盖输入倒序、同名不同存储、多对象、descriptor
  转换、首次键顺序、200/201/400/800及精确/少一预算。200/400/800
  work44970/108899/234285；git diff --check通过。
- 证据build/review/codex-big-object-accessors/descriptors-build.log、
  descriptors-native.log、descriptors-tests.log、descriptors-fixture.log。
  尚未接真实文件/图adapter及源码发布，无新增完整big记录；全量big/RSS
  及暂停语料未恢复。

## 对象缓冲访问器的显式描述符读取（2026-11-14）

- ObjectBufferMode替代布尔methods参数，Data/Methods保持原契约；新
  Descriptors模式保留Accessor类型与payload，并提供IsBufferAccessor。
  锁定ExtractObjectDatas忽略payload，故不要求其等于零、不猜测函数身份。
  现有family/constants/class-self消费者仍用Methods，普通writer仍在
  写出任何文本前拒绝访问器；本轮不扩大源码发布范围。
- 原生object_buffer_test 1/1通过（0.02s），包含原primitive样例及
  1/200/201/400/800访问器、非零payload、严格模式拒绝、空输出和
  work/bytes精确/少一预算。200/400/800工作量8713/21732/49973，
  保持现有按键排序的增长。构建通过，固定编译样例22/22（56.006s），
  git diff --check通过。
- 证据build/review/codex-big-object-accessors/buffer-build.log、
  buffer-tests.log、buffer-native.log、buffer-compiled.log。
  后续仍须将buffer键/描述符与已证明安装序列关联，合并getter/setter，
  核对属性顺序并完成family与源码对应。无新增完整big记录；全量big/RSS
  及暂停语料未恢复。

## 对象访问器共享私有安装投影（2026-11-14）

- 新ProjectObjectDefinitions重新发现对象成员候选，复用共同效果前驱、
  支配与观察census，证明allocation到最后安装的私有区间。类入口保持
  原行为；对象不继承类私有store、prototype读取、实例初始化home例外，
  不应用类原型被覆盖数据写入的删除规则。
- 空对象与缓冲对象对照覆盖纯分支/纯循环、拆块及完成后观察；提前逃逸、
  效果屏障、条件/重复安装和仍被使用的安装结果拒绝。改变候选order被
  重新发现拒绝；精确/少一bytes与work预算通过。200/400/800单访问器
  投影work85873/171473/342673，拆块112509/224709/449109，几何检查通过。
- 构建通过，原生4/4（2.87s），固定编译样例22/22（56.360s），
  git diff --check通过。证据build/review/codex-big-object-accessors/
  projection-build.log、projection-tests.log、projection-native.log、
  projection-compiled.log。
- 这是正常图层面的安装区间证明，尚未验证buffer描述符/访问器合并、
  property顺序、family准备及源码对应，也不是新的phased源码验收。
  混合晚数据写入需与LiteralPlan组合，不能跳过。生产源码发布范围
  未扩大，无新增完整big记录；全量big/RSS及暂停语料未恢复。

## 对象/类成员共享候选发现（2026-11-14）

- 新MemberDefinitionSite/FindMemberDefinitions以typed receiver区分新建
  普通对象与类，复用函数身份、home输入、getter/setter配对及唯一消费
  检查。FindClassDefinitions保留类入口，诊断enum名称保持兼容；对象
  不继承类实例初始化的额外home消费例外。类投影重新发现类候选，新增
  负例证明对象候选不能经类投影获得错误的非枚举描述符。
- 这是生产候选发现层，尚未接入对象缓冲区/描述符合并/构造投影与源码
  发布；不等于访问器反编译完成。候选允许周围存在对象观察或屏障，
  后续构造证明必须拒绝不安全移动。键、命名标志及arity限制记录为
  表示缺口；未添加同块或相邻条件。
- abc_structure/class_initializers_test构建通过；对象/类原生4/4通过
  （2.82s），固定编译样例22/22通过（56.240s）。对象候选覆盖
  1/200/201/400/800、getter/setter/配对/拆块、错误home、函数逃逸、
  精确与少一预算。单访问器200/400/800工作量44941/89741/179341，
  拆块58159/116159/232159；几何倍率检查通过，git diff --check通过。
- 证据build/review/codex-big-object-accessors/member-build.log、
  member-native.log、member-compiled.log、member-scaling.log。
  本轮无新增完整big记录，全量big/RSS及暂停语料未恢复。

## 访问器部分描述符语义核验（2026-11-14）

- 从锁定的ets_runtime f04900cf提交核验ExtractObjectDatas和
  RuntimeDefineGetterSetterByValue；本机checkout的HEAD不同，未用其
  作为版本依据。ACCESSOR是AccessorData；undefined getter/setter在
  更新描述符中表示缺席，保留已有另一半，不是清空。普通对象与类的
  enumerable也不同。证据及恢复义务见docs/reference/object-accessors.md。
- 扩展buffered_object_accessors，重复getter跨setter安装保留setter与
  首次插入键顺序。默认/O0重新编译、更新hash及拒绝位置；独立模型
  80场景/4负例通过，定向测试1/1通过（0.060s）。证据
  build/review/codex-big-object-accessors/descriptor-merge/test.log。
- 当前缺口横跨常量描述符、私有构造及family绑定；kMethodBody可复用
  分析入口，但不能把类owner/非枚举投影直接用于对象。生产接受范围
  未扩大，无新增完整记录；全量big/RSS及暂停语料未恢复。

## 对象缓冲区访问器缺口样例（2026-11-14）

- ThemeManager的4377434 pc9常量池含Accessor占位，随后安装getter。
  当前ReadObjectBuffer只支持数据值与显式启用的方法条目；对象常量、
  创建上下文及DataProperty打印模型尚无完整访问器链路。不能把占位
  当成undefined数据属性或伪造getter后宣称恢复。
- 新buffered_object_accessors默认/O0保留源码、ABC、编译器hash及
  精确拒绝；独立描述符模型40场景、3个负例覆盖延迟执行、接收者、
  getter/setter描述符与arity、键顺序、异常及新对象/访问器身份。
  编译样例测试1/1通过（0.058s），两种产物均验证当前拒绝；尚无
  反编译产物运行差分。本轮未修改生产接受范围、无新增完整记录。
- 证据build/review/codex-big-object-accessors/fixture.log和default、O0
  导出目录。后续必须共同证明访问器创建/home绑定、私有构造安装顺序、
  捕获与异常以及源码对应；全量big/RSS与暂停语料未恢复。

## 当前修复：类原型上被后续方法覆盖的定义（2026-11-14）

- ThemeManager/4375799在4376724的类创建pc155后，访问器安装与方法
  之间有三次原型自值own store（pc745/752/759），随后同键真实方法
  覆盖；未归属写入触发ClassDefinitionProjection的效果链拒绝。
  独立TS重载声明样例复现相同拒绝，生产不按重载语法或名称派发。
- ProjectClassDefinitions使用公共copy/phi身份和原始效果支配证明同一
  私有原型的后续真实方法覆盖，并比较删除前后的完整首次定义键顺序。
  不同原型读取按类owner合并顺序，既有键交错可接受；读/逃逸/错误键、
  首次插入顺序变化与未证明的静态构造器写入继续拒绝。公共私有效果链、
  catch/逃逸约束不变，描述符依据已有pinned StoreOwn语义。
- 新class_overload_writes默认/O0均完整，普通与try内类共76场景差分，
  3个语义负例。Node stripTypeScriptTypes只擦除oracle的类型/签名语法，
  原TS/hash/编译命令留档；源码不进入引擎。
- 构建通过；类初始化原生3/3（1.97s）、扩展别名原生对照通过；固定编译
  样例21/21（53.473s）。新增覆盖1/200/201/400/800、复制/换寄存器/
  分块、精确与one-below预算；分块200/400/800工作量253795/508358/
  1018947。git diff --check通过。
- ThemeManager越过类初始化错误，目前停在4377434 pc9的
  BodyEmitError::7 / ObjectBufferError::2。本轮没有新增完整big记录。
  第二批复验仍7/12完整，原七个完整源码逐字节不变；证据见
  build/review/codex-big-theme/batch-final/。
  其余证据同目录父级build-native.log、overwrites-alias.log、fixture.log、
  native.log、compiled.log、fixed-target/manifest.json及overloads/fixed/。
  全量big/RSS与暂停语料未恢复，数组晚选择缺口及整体目标仍未完成。

## 数组构造证明的内部阶段分离（2026-11-14）

- 将Construction的数组身份/游标归属发现提取为DiscoverStorage，返回
  私有StorageCandidates；该类型不携带表达式、效果顺序、异常或逃逸
  证明，不能作为ArrayInitializationPlan发布。Run仍依次执行Operands、
  must-reach事件链、catch检查与Census后才返回完整计划。
- 这是为接入选择构造证明准备的内部重构，接受范围未扩大。未把隔离
  probe的非OpResult放行带入生产，也未移除数组顺序/对应检查。
- 新诊断确认late_available的phi4在ExpressionForest::Array仍构造为
  SymbolExpr，最终输出才成为undefined；因此问题不能归因于输入已被
  合法常量折叠。原始分配点、选择赋值与源码构造的执行映射必须共同证明。
  证据build/review/codex-big-array/forest-trace.log及forest-trace输出。
- 构建通过；原生array_initialization_test 1/1通过（1.25s）。固定编译
  样例20/20通过（54.531s），git diff --check通过。证据storage-build.log、storage-native.log、
  storage-compiled.log均在build/review/codex-big-array/。
- 第二批仍7/12完整，本轮无新增完整记录；全量big/RSS与暂停语料未恢复。
  下一步需让存储候选参与选择发现，再以原始图封闭构造/操作数/效果证明，
  同时验证表达式执行位置，不能仅让完整计划接受晚phi。

## 条件展开：隔离放行实验发现对应义务（2026-11-14）

- 在build/review/codex-big-array/probe-retained.cc中仅作诊断地绕过
  Operands的非OpResult拒绝，未修改生产源码。原始分支分配样例转为
  kOrder；late_available样例却被后续管线标为完整，输出
  `[]; return [...void 0];`，独立Node差分抛TypeError，确认错误。
- 这是破坏前置证明后得到的反例，不是当前生产可达的错误输出。生产
  保留kOperand拒绝；不能把后续验证当作提前放行候选的安全兜底。
  扩展必须同时证明选择值的来源、分支保留、数组操作数绑定及执行顺序。
- 原始phi在多次数组证明调用中仍为canonical4、use17，故不能将此实验
  描述为已恢复的选择或合法undefined常量折叠。ExpressionForest::Array
  通过Use构造元素，TreeOperands::Input又依赖logical_values/flow映射；
  后续需追踪选择映射及构造依赖，而非只放宽数组拓扑检查。
- 证据retained-default/manifest.json、retained-late_available-default/
  的manifest/source、retained-oracle.log、retained-trace.log均位于上述
  build目录；诊断可执行文件未替换build/regression/abc_structure。
  本轮生产实现未变，第二批仍7/12完整，整体目标未完成。

## 条件展开的可用性边界对照（2026-11-14）

- 对照确认缺口是“晚于目标数组分配的选择合流”，不只是在分支中分配
  空数组。提前完成`value ?? []`再展开，默认/O0均完整并通过129场景
  运行时差分；提前分配empty、仍在外层分配后选择`value ?? empty`，
  默认/O0仍是ArrayInitializationError::kOperand。显式条件表达式的
  临时对照同样表现为早选择成功、晚选择拒绝。
- selected_array_spread新增early与late_available源码/ABC/hash/命令。
  early两项强制完整并跑差分，late_available两项精确拒绝；连同原样例
  六个编译配置的定向测试1/1通过。成功对照不替代原样例的恢复要求。
- 接口调查：选择恢复依赖已验证LiteralPlan，带spread的ArrayInitialization
  又在LiteralPlan之前要求单一OpResult与线性效果链，存在先后依赖。
  需要分别承载数组身份/游标/提交拓扑与操作数分支/效果/异常证明，或
  对私有分配调度提供完整对应证明。不可通过提前放行候选计划冒充已验证。
- 证据build/review/codex-big-array/controls/results.json、early-default、
  early-O0、late_available-default、late_available-O0与controls-test.log。
  未修改engine；第二批仍7/12完整，全量big/RSS与暂停语料未恢复。

## 当前定位：条件合流值作为数组展开操作数（2026-11-14）

- LazyArray/4381330的ArrayInitializationError::kOperand定位到Operands
  的OpResult来源检查：外层数组11的use26使用phi值8。数组分配后，
  条件分支选择输入或空数组，再执行spread；不是单一操作结果。
- 独立selected_array_spread源码`[...(value ?? [])]`默认/O0均复现同类
  精确拒绝。源码模型129场景、3个负例检验nullish默认、数组/对象身份、
  迭代器getter/receiver/next/done/value顺序、异常与return观察。
  定向1/1通过；尚无反编译运行时差分成功，本轮未修改engine。
- 带spread时BuildArrayInitializations先于LiteralPlan运行；普通数组
  元素选择恢复不覆盖这条路径。除OpResult限制外，Consume/Event还要求
  线性效果链，单独放行phi不足以证明条件分配、效果和异常的所有权。
  后续需共享selection/construction证明或有独立语义证明的私有分配调度。
- 证据build/review/codex-big-array/：隔离probe.cc/probe.log（非生产
  构建）、output/manifest.json、fixture-default/fixture-O0、fixture.log；
  字节码见build/review/codex-big-rest/array-instructions.jsonl。
  第二批仍7/12完整；全量big/RSS及暂停语料未恢复，整体目标未完成。

## 当前修复：被捕获rest参数的私有覆盖证明（2026-11-14）

- RestOwnership新增按需私有覆盖证明：公共CellPlan解析真实分配单元，
  copy/phi身份索引确认rest数组，正常/分阶段值流支配证明覆盖早于所有
  后续潜在观察。仅允许已验证私有声明前缀中的原始scalar store；不依赖
  指令相邻、固定寄存器或同块。ABI census保留真实scalar读取计数，并用
  原始body/frame/environment独立重推同一所有权证明。
- captured_rest默认/O0现均完整；加入try/catch变体后，两个导出共114
  Node运行时差分场景及4个语义负例通过，历史拒绝转为prior_refusal。
  原生覆盖copy/寄存器/分块、1/200/201/400/800规模、精确与one-below
  预算；读/逃逸早于覆盖、错误cell/value、缺失store和分支绕过均拒绝。
  分块200/400/800工作量81849/163049/325449，近似线性。
- 构建通过；固定编译样例19/19（53.038s），rest/参数绑定原生3/3
  （1.32s），git diff --check通过。观察前沿仍保守包含无关效果，属于
  alias精度缺口；未把CellInitialization当作reaching-value证明。
- LazyArray已越过rest/ABI拒绝，当前停在4381330方法的
  ArrayInitializationError::kOperand。第二批12记录复验仍7/12完整，
  其余四类拒绝不变。本次没有新增完整big记录，整体目标仍未完成。
- 证据build/review/codex-big-rest/：build-abi.log、build-tests.log、
  native-fixed.log、phased-fixture.log、compiled.log、ctest.log、
  fixed-target/manifest.json、batch-final/manifest.json。全量big/RSS与
  暂停语料未恢复。下一步定位LazyArray的数组operand所有权。

## 当前定位：被捕获rest参数的初始化覆盖（2026-11-14）

- 第二批4380458/LazyArray在rest所有权检查拒绝：生成rest数组前，原始
  单个实参被存入新建词法环境。独立capture(head, ...items)返回闭包读取
  items，在默认/O0均复现RestOwnershipError::kArgumentUse。
  默认样例pc8与pc12写相同depth0/slot1，分别存原始实参与rest数组。
- 新captured_rest源码/ABC/编译命令/hash及精确拒绝证据进入测试。
  源码模型57场景、4个语义负例、200/201/400/800参数、数组/元素身份、
  跨调用隔离、闭包读取后的持久修改与length通过；定向测试1/1通过。
  当前仍是源码模型和拒绝回归，没有反编译运行时差分成功。
- RestOwnership已允许私有声明store前缀，但raw argument def-use检查
  仍拒绝store。不能直接放行：需要实际cell身份、rest值的覆盖及覆盖支配
  所有可观察读取/调用/逃逸的公共证明，保留异常路径与效果顺序。
  CellInitialization仅证明已初始化，不等于覆盖后的reaching value。
- 证据build/review/codex-big-rest/的probe.log、captured/output、
  fixture-default、fixture-O0与fixture.log。本轮未修改engine，第二批仍
  7/12完整；全量big/RSS与暂停语料未恢复，整体目标仍未完成。

## 当前定位：默认函数存入被捕获参数单元（2026-11-14）

- 4372490/Decorators的4373794方法在第3参数默认值恢复时拒绝，字节码
  在missing分支创建函数后存回本地参数cell。独立`f = () => a`样例在
  f被返回闭包捕获时复现kOuterBinding；直接在当前函数调用f的对照完整。
  默认函数改为返回常量仍拒绝，说明限制在目的参数单元而非捕获a本身。
- CellParameterDefaultProof只有incoming read/guard模型；Residual固定搬走
  read/guard，BuildCellParameter及VerifyCellParameterSource又固定读取
  ValueLexicalLoad并要求每个默认值有SignatureCapture和guard exception。
  因而不能仅放宽Discover，需要初始化表达式的typed证明、参数环境/函数
  family绑定和残余图/签名的独立对应验证，避免把可更新参数cell冻结成entry。
- 新captured_function_default默认/O0及编译身份/hash/精确typed拒绝纳入
  测试；源码模型1536场景、2负例、length/undefined-only默认、可更新捕获、
  receiver和异常时机通过；定向1/1通过。尚无反编译差分成功，本轮未改
  engine、未新增完整记录；当前第二批仍7/12完整。
- 证据`build/review/codex-big-decorators/`的instructions.jsonl、case0/1/2
  与各独立源码/ABC、fixture-default/fixture-O0和fixture.log。
  git diff --check通过。全量big/RSS及暂停语料未恢复，整体目标未完成。

## 当前推进：无独立guard的模块读取进入字面量（2026-11-14）

- 从历史全量结果选取4324636之后12个拒绝记录，当前版本定向复验已有
  ActionSheet、PopContainer、TipsButton、ToastManager四个完整。其余三个
  LiteralError::kLateValue定位为模块本地读取没有独立TDZ guard。
- LiteralExpression现在接受完整IndexModuleEvaluations索引已验证的模块
  读取，包含初始化本地及namespace读取。仍要求索引存在、语言值domain、
  表达式能力、单一拥有者、原始效果/异常顺序；有guard时仍计入配对事件。
  未新增虚假guard，未放宽公共模块验证器的外部未初始化读取拒绝。
- 新恢复4333259/Segment（130方法）、4340438/SegmentedContainer（51）、
  4364636/Toast（116）；新批12个记录7个完整，全部7个官方es2abc语法
  解析通过。剩余4372490默认参数、4375799类初始化、4380458 rest归属、
  4382847类自身顺序、4385323表达式归属仍拒绝，未刷新全库统计。
- literal_plan_test扩充本地/namespace/guarded读取1/200/201/400/800，
  验证源码树、排序/归属篡改、缺模块证据和未初始化外部读取反例；
  几何规模工作增长小于3倍。2/2原生1.73秒，扩充后literal复验0.78秒。
  既有16/16编译源码53.558秒；新unguarded_module_literal默认/O0各通过
  256场景差分和2负例（live binding替换、callee改写、getter/故障顺序），
  其1/1独立测试通过，源码和依赖hash均纳入receipt且不进入engine。
- 证据`build/review/codex-big-next-batch/`：targets、current/manifest.json、
  module-fixed/manifest.json及syntax.log、module-build.log、native.log、
  literal-build.log、literal-native.log、compiled.log和unguarded.log。
  构建及git diff --check通过。全量big/RSS及暂停语料未恢复，整体目标未完成。

## 当前推进：同字段多个选择的完整归属（2026-11-14）

- 删除ObjectRoute/ReferenceObject的每字段单选择限制及其冗余索引。
  原始field owner及完整Domain共同拥有所有选择；保留反向构建、独立
  正向区间、联合选择发生点和最终源码流检查，不跳过效果或异常证明。
- 修复重建差异：融合后的字段RHS由BeforeLogicalFusion还原为
  EffectSnapshot。ReferenceArguments及FindJointSelectionUses现在沿该
  快照的唯一原始consumer继续候选归属，与CrossRegionValue一致；候选
  不授权移动。此前proofs=2/fresh=0和后续keep重建失败均已消除。
- literal_sibling_selections默认/O0均完整，各通过3072场景Node差分及
  2负例，旧typed拒绝移为prior_refusal。普通双nullish算术字段对照也完整。
  Native新增单字段200/201/400/800选择、copy/改名/块分割、exact/少一
  工作预算、删除route成员及无关debugger效果反例；增长小于3倍。
- 4324636/DateTimePicker.ets的91方法完整输出，官方es2abc语法解析通过。
  12个定向记录全部完整。16/16编译源码56.665秒；原有3/3相关原生16.75秒；
  扩充后的logical_reference_routes_test复验7.30秒通过；新样例最终定向
  复验通过。构建及git diff --check通过。合成native没有提供字面量常量池，
  完整AST/源码差分由编译样例覆盖，不把缺常量池的Tree调用当引擎回归。
- 证据`build/review/codex-big-date-picker/`：joint-diff.log、keep.log、
  final-build.log、compiled-fixed.log、native-fixed.log、siblings-native-final.log、
  fixture-final.log、fixed-default/fixed-O0、big-ancestry/syntax.log及
  targets-final/manifest.json。全量big/RSS及暂停语料未恢复，整体目标未完成；
  定向12/12不能替代全库验收。数值fallback的分期森林重建缺口仍单独待修。

## 当前定位：同一字段中的并列选择结果（2026-11-14）

- 当前HEAD下4324636/DateTimePicker仍在4325688方法的call77/property8
  拒绝。独立复现`target.method({value: (a?.read() ?? 0) -
  (b?.read() ?? 0) + 1})`；去掉对象包装、直接作为参数的对照完整输出。
  问题位于多选择结果的字段组合，不能归因于可选调用或算术本身不支持。
- IndexSelections标记同字段多个region为ambiguous_fields，ObjectRoute和
  ReferenceObject据此拒绝。仅解除这两处数量限制的实验仍失败：复杂
  样例及big进入VerifyJointSelectionUses重建不一致，普通双nullish字段
  进入EvaluationObligation::kTemporaryReason拒绝。实验已撤回，生产未改。
- 新literal_sibling_selections默认/O0配对及hash/命令/精确typed拒绝纳入
  测试；独立源码模型3072场景、2负例通过，定向测试1/1通过。明确这是
  源码oracle及拒绝锁定，不是反编译差分通过。下一步需要同步修复字段
  domain的联合选择归属重建与求值计划校验，而非删除校验。
- 证据`build/review/codex-big-date-picker/`：next-detail.log、case0/1/2、
  case0-multi/case2-multi、throw.log、big-multi、restored-build.log、
  fixture-default/fixture-O0及fixture.log。当前定向完成仍11/12；全量big、
  RSS及暂停语料未恢复，整体目标未完成。

## 当前推进：字面量参数之前的独立求值（2026-11-14）

- LiteralFieldForests只证明allocation到最后definition的完整构造区间，
  不再额外要求callee与allocation相邻。更早参数允许在两者之间执行；
  PhaseComposition仍按原始操作数逆序消费各区间、验证callee/receiver、
  catch状态和完整效果顺序后才恢复调用。没有忽略中间效果或新增形状分支。
- 新phased_literal_argument_prefix默认/O0各通过768场景Node差分及2负例，
  覆盖捕获变量TDZ读取、对象内nullish、callee改写、receiver、同步异常、
  thenable读取/完成/拒绝及await。原生增加先行getter参数、寄存器改名、
  copy/块分割、链式调用，保留200/201/400/800及exact/少一预算证明。
- 4312434/PanelManager.ets的83方法完整输出，官方es2abc语法解析通过。
  12个定向记录现11个完整，仅4324636/DateTimePicker仍拒绝。既有14/14
  编译源码54.016秒，新样例独立1/1通过；2/2相关原生3.89秒；构建及
  git diff --check通过。全量big/RSS及暂停语料未恢复，整体目标仍未完成。
- 单独发现数值fallback（`source.value ?? 0`）的重建不一致：森林构建
  将原始branch计为字段prefix，最终Derive丢失该prefix而严格相等校验
  拒绝。隔离样例case0在改动前已触发EvaluationError::kOwnership；
  捕获变量case1/3/4在解除更早callee阻断后到达相同检查。保留拒绝，
  未以undefined成功样例声称数值fallback已支持，未删除重建验证。
- 证据`build/review/codex-big-panel-manager/`：build.log、native-build.log、
  native.log、compiled.log、prefix.log、targets-final/manifest.json、
  targets-final/panel-syntax.log。未解决重建问题的独立case*.js/.abc、
  forest-diff.log及prefix-diff.log供后续定位；隔离probe不进入生产。

## 当前推进：带效果谓词的候选归属（2026-11-14）

- `??` 的结果进入可执行类型转换的比较时，纯谓词索引不应充当候选
  发现的限制。IndexPredicateRoots新增显式候选模式，仅沿原始唯一inline
  consumer寻找branch；纯模式和其余调用者保持原合同。候选不授予移动
  权限，最终Domain及源码流仍证明效果、异常、可用性和执行次数。
- 新coercing_nullish_conditional_argument默认/O0完整，各通过1280场景
  Node差分和3负例；覆盖getter、Symbol.toPrimitive、故障、callee改写、
  receiver以及nullish/falsy语义。源码仅作外部oracle。原生验证正常/分期
  图、正逆编号、200/201/400/800、循环/保留/快照边界、效果/异常及预算。
- 4305606/ImagePanel.ets的98方法完整输出，官方es2abc语法解析通过。
  当前12个定向记录10个完整，4312434/PanelManager、4324636/DateTimePicker
  仍拒绝。构建通过；3/3相关原生12.87秒；14/14编译源码61.454秒；新样例
  最终定向复验通过；git diff --check通过。全量big/RSS及暂停语料未恢复，
  整体目标未完成，不能据此刷新全库统计或声称全库内存合规。
- 证据`build/review/codex-big-image-panel/`中的final-build.log、native.log、
  compiled.log、coercing-final.log、candidate-big/syntax.log及
  targets-final/manifest.json。

## 当前推进：模块保护事件的选择分支归属（2026-11-14）

- SelectionArmCoverage此前把ModuleGuard计为孤立根，导入绑定调用与嵌套
  字面量组合时无法证明整个arm闭合，外层选择因此丢失。现复用公共
  IndexModuleEvaluations核验原始read/guard配对，再把guard事件归入read
  的原始操作数森林。保留事件计数、异常及最终Domain/源码流证明，没有
  忽略保护操作或放宽相邻/阶段配对合同。
- 新module_guarded_literal_arm默认/O0完整反编译，各通过3072场景Node
  差分及2负例，覆盖条件执行、getter/调用/故障顺序、两个receiver、callee
  改写及导入live binding在参数求值中变化。初始化后值为undefined的绑定
  测试是TypeError证据，不冒充未初始化模块TDZ测试。oracle依赖hash纳入
  测试检查和receipt，依赖源码不进入engine。
- 当前12个定向记录9个完整、3个拒绝。本次新增4290256/FeedbackMenu.ets
  （194方法）及4295815/FloatMenu.ets（104方法），均官方es2abc语法解析
  通过。剩余4305606、4312434、4324636仍拒绝，未刷新全库计数。
- 构建通过；4/4原生模块/覆盖回归9.46秒；13/13编译源码53.218秒；
  git diff --check通过。证据`build/review/codex-big-feedback/`的build.log、
  tests-build.log、tests.log、compiled-final.log、big-fixed/syntax.log、
  remaining-fixed/manifest.json及4295815-syntax.log。全量big/RSS和暂停
  语料未恢复，整体目标未完成。

## 当前推进：正式接入phi边纯常量重新物化（2026-11-14）

- SimplifyValues在原有identity-rewrite证明和pure-tail专化之后，批量给
  共享/跨边的语言域纯字面量建立独立phi输入定义。保留ValueId；按原始
  edge/use索引分裂边，同边所有phi incoming共同转移，旧无用纯副本删除。
  重建核验原始发生点、精确整数/浮点位模式、domain、origin及边对应，
  最后再次VerifyValueUses/VerifyValueFlow。失败不提交候选图。
- 最初全局实验出现29个ExpressionError::kOrigin回归：新增jump继承了
  末尾墓碑指令的kElidedPure。现仅复制位置并显式标记新增活跃transfer为
  kRetained，验证阶段也核验该标记；29个回归全部消除，未豁免来源验证。
- 正式构建对4267527/DragLoading.ets（42方法）完整输出，官方es2abc
  --module --extension=ts --parse-only通过。配对default/O0均完整，
  各通过3072场景及2负例；default旧拒绝移为历史证据。
- 原生新增共享多phi输入、精确负零/NaN、拒绝效果producer、幂等、
  200/201/400/800、最小工作预算/少一、资源不足事务回滚。4/4相关
  native为11.16秒；12/12编译源码54.008秒；最终定向fixture再次通过。
  构建和git diff --check通过。当前未刷新全库完成数。
- 证据`build/review/codex-big-next-selection/`的final-build.log、
  final-tests.log、final-compiled.log、production-big及其syntax.log。
  独立MaterializePhiLiterals入口复用同一变换，供组合/验证调用；未引入
  测试专用生产API。全量big/RSS及暂停语料未恢复，整个目标未完成。

## 当前推进：phi边纯常量重新物化原型（2026-11-14）

- 隔离原型在每个需要的原始phi入边上分裂边，建立语言域、无效果/异常的
  ValueCopy字面量定义，并把该边全部phi incoming同步重定向到新边。
  phi operand仍是ValueId；无剩余读取的旧常量副本删除。预算计入新增
  block/edge/op/value/use/origin与索引，原型未接入生产源码。
- 多读取常量的两个phi发生点都必须物化，包括与旧定义同块的一条边；
  仅处理跨块边仍保留共享旧副本，构造Native义务无法成立。已经独占且
  位于原始输入边source的副本不重复拆边，后续需验证幂等与任意编号。
- 最终原型通过VerifyValueUses/VerifyValueFlow，默认配对样例完整输出，
  3072场景Node差分与2负例通过。big记录4267527/DragLoading.ets的
  42个方法完整生成，官方es2abc --module --extension=ts --parse-only
  返回0。均为隔离原型结果，不能计为当前生产引擎已修复或更新全库计数。
- 原型代码`build/review/codex-big-next-selection/phi-rematerialize.inc`，
  构建脚本rematerialize-probe.py，样例rematerialize-probed4，big输出
  rematerialize-big及其中syntax.log。尚缺独立变换证明（新节点/边、
  phi对应、精确位模式、非恒定效果不变）、资源预算/200/201/几何规模、
  幂等和有害变异测试。下一步将原型整理为有证书的通用变换并跑相关回归。
  生产工作树未改，全量big/RSS和暂停语料未恢复，整体目标未完成。

## 当前推进：整数回退的多phi发生点（2026-11-14）

- 隔离IndexPhiExpressionInputs诊断进一步确认：常量op15有两个真实输入
  use43/use44，observations.multiple为true；两者都是同一值选择的原始
  phi边。其他常量op9/op32/op37各有唯一发生点。这解释了仅证明常量
  无效果、允许跨越PhiTails仍不能恢复的原因；不是尾部支配检查单独阻挡。
- 试验仅给语言域纯ValueCopy常量豁免尾部可达性，保留独占use条件，
  default样例仍为相同CallReference拒绝。没有把此试验写入生产源码。
  删除multiple检查会让现有单consumer表示丢失另一条边，不能作为修复。
- 下一实现应给每个原始phi边保留可验证的常量发生点。可研究通用纯常量
  边上重新物化（保留ValueId、原始phi边对应和精确字面量位模式），或扩展
  源码常量发生点表示。需要独立证明常量无效果/无异常、无内部sentinel、
  不改变非恒定值的求值次数；批量建立边/使用索引，禁止逐phi遍历全图。
  原ValueRewrite验证要求图数组尺寸相同，新增边/节点必须有单独的变换
  证明，不能混入普通ReplaceUse后跳过验证。
- 本次隔离构建/运行完成；证据为
  `build/review/codex-big-next-selection/phi-observe-probe.log`与
  `phi-constant-probed/manifest.json`。未修改生产代码或新增完整记录；
  工作区除状态记录和原有sample.tar.gz外保持干净，整体目标未完成。

## 当前推进：整数回退的构造依赖定位（2026-11-14）

- 对4bc2cf1a的独立default样例增加隔离诊断。ConstructionDependencies
  的root17覆盖6个事件，原始支配区间也是6个；唯一bad节点为slot15，
  Role::kOperation/EvaluationKind::kRoot，即提前保存的整数副本。
  非遗漏字段、非效果事件数量不足，也不是optional predicate发现失败。
- 公共PropagateLiterals在src/analysis/value_simplify.cc明确保留phi输入
  的SSA身份。隔离实验放开该边界后，样例在transform_stage得到
  ValueSimplifyError::kInvalidGraph；value_verify要求phi operand为ValueId。
  因而不能直接把整数写入phi输入，不能绕过这一IR合同。
- 下一实现方向需要保留ValueId及原始发生点：证明纯常量重新物化，或让
  构造前缀显式拥有保留的定义。当前SelectionSnapshot只消费已保存值，
  本身不消除构造作用域内的定义，也不能作为放宽Native检查的理由。
  新变换必须核验原始rewrite/来源、可用性、使用次数及效果/异常顺序；
  非常量getter、mutable phi与内部sentinel不得套用纯常量结论。
- 本次没有生产/测试代码变更，未新增完整记录。隔离构建与执行均完成，
  证据在`build/review/codex-big-next-selection/`的dependency-probe.log、
  ready-probe.log、literal-probe.log及literal-probed/manifest.json；
  未重复全套回归或恢复全量big/RSS。整体目标仍未完成。

## 当前推进：条件构造的提前保存整数回退（2026-11-14）

- 当前14da37c9构建复查原12个定向记录，6个完整生成、6个仍拒绝；
  `remaining-current/manifest.json`为当前证据。ImageDialog.ets记录
  4225411（166方法）也因上一修复完整生成，官方es2abc语法解析返回0。
  这是定向集而非全库完成数，没有恢复全量big/RSS或暂停语料。
- 下一记录4267527的方法4268235仍拒绝call98/property60。普通流中
  optional predicate决定构造对象，字段nullish回退整数提前保存，随后
  跨选择进入字段。独立conditional_numeric_fallback复现默认精确拒绝；
  O0完整生成并通过语法及3072场景Node差分，两个错误顺序/真值负例被识别。
- 控制实验：直接谓词而非optional仍在整数0/7回退时拒绝；字符串、
  -0、false、null、参数回退或去掉字段nullish均完整生成。当前证据
  指向提前保存值在条件构造中的归属，而不是常量0或属性名特判。
  后续需跟踪构造域与回退值的原始发生点/作用域，不能解除效果证明。
- 本次仅增加配对样例、外部oracle与回归，没有生产变更；沿用已构建的
  14da37c9引擎。编译源码12/12通过（51.693秒），git diff --check通过。
  证据在`build/review/codex-big-next-selection/`的next-detail.log、
  probe.log、case0至case10、fixture-default/O0、compiled.log和
  image-dialog-syntax.log；定向集位于
  `build/review/codex-big-nested-arithmetic/remaining-current/`。
  默认拒绝仍是缺口，整个big.abc目标未完成。

## 当前推进：嵌套选择前缀的参数归属（2026-11-14）

- FindConditionalExpressions复用ReferenceArguments与已有唯一use索引，
  允许拥有原始参数发生点的cross-region值成为嵌套选择前缀候选。保留
  Domain反向构造、独立正向效果区间、Reference及最终源码流核验；
  不新增索引或逐候选图遍历，不按算术操作枚举或样本身份分派。
- 直接删除header放置检查的实验导致debugger/header及构造arm回归，
  已丢弃。最终规则要求原始独占参数归属；无归属语句和字面量构造组
  仍遵守各自合同。相关负例和既有构造配对回归均通过。
- big记录4211843（CustomDialog.ets，304方法）现在完整生成，官方
  es2abc --module --extension=ts --parse-only返回0。此为单记录结构/
  源码生成与语法证据，未声称真实应用或设备运行，也未刷新全库计数。
- nested_arithmetic_argument默认/O0均完整输出并通过3072场景运行差分
  及2负例；旧精确拒绝移为历史证据。构建通过，5/5原生回归30.38秒，
  编译源码11/11为54.803秒，git diff --check通过。
- 证据在`build/review/codex-big-nested-arithmetic/`的big-owned、
  big-owned-syntax.log、owned-build.log、owned-tests.log与
  owned-compiled.log。全量big/RSS及暂停语料未恢复，整体目标未完成。

## 当前推进：跨嵌套选择的算术参数回归（2026-11-14）

- big记录4211843/方法4212641的call106/property60拒绝已缩小到普通流
  嵌套条件参数：内层选择前的算术值在内层join之后参与外层arm结果。
  FindConditionalExpressions的child header放置检查拒绝该前缀；备用
  SelectionArmCoverage没有嵌套选择归属，不能覆盖整个arm。单层选择算术
  和不含跨选择算术值的嵌套条件控制样例均完整生成。
- 新nested_arithmetic_argument独立配对样例固定默认/O0精确拒绝；
  3072场景的顺序模型覆盖getter、Symbol.toPrimitive、故障注入、callee
  改写、receiver及NaN/负零，2个负例验证callee和算术求值顺序。
  两种ABC仍未恢复，拒绝断言仅保存缺口，不能计为成功反编译。
- 本次没有生产变更；沿用99f347e4已构建引擎。新定向测试通过，编译源码
  11/11通过（50.951秒），git diff --check通过。诊断与控制样例在
  `build/review/codex-big-nested-arithmetic/`，big操作记录在
  `build/review/codex-big-call-next/fourth-detail.log`。
- 下一步需统一候选嵌套选择与原始表达式的拥有关系，再由公共效果/异常
  顺序证明核验；不得只追加允许的placement类型，也不得每分支重建全图
  索引。全量big/RSS及暂停语料未恢复，整个目标未完成。

## 当前推进：普通流纯谓词归属接入（2026-11-14）

- FindConditionalExpressions的expression_owned此前只准入直接branch或
  单层ToBoolean/LogicalNot，漏掉nullish结果经纯比较进入外层条件的拥有者。
  现复用本函数原有IndexPredicateRoots，按唯一纯内联祖先到原始branch
  发现候选；不扩张操作枚举、不新增索引。保留/快照、效果、异常及循环边界
  仍由公共分析拒绝，Reference域及最终源码流继续证明实际执行顺序。
- normal_nullish_conditional_argument默认ABC现在完整输出，默认/O0均通过
  896场景Node差分及2负例，默认旧拒绝移为历史证据而非测试成功替代物。
  IndexPredicateRoots测试扩展为normal/phased和混合unary/binary，覆盖
  反向编号、200/201/400/800、exact/少一预算和边界拒绝。
- big记录4211843仍不完整；当前首个报告变为方法4212641的call106/
  property60引用拒绝，不能计为新增完整记录。未更新全库完成数。
- 构建通过，6/6相关回归32.11秒；编译源码10/10为51.757秒；
  git diff --check通过。证据`build/review/codex-big-normal-reference/`
  的predicate-fixed、big、required-tests.log和compiled.log。
  全量big/RSS及暂停语料未恢复，整个目标仍未完成。

## 当前推进：普通流嵌套选择参数缺口（2026-11-14）

- 当前构建复查原12个CallPlan定向记录，4个完整生成、8个仍拒绝；证据
  `build/review/codex-big-literal-call/remaining/manifest.json`，非全库计数。
- 下一记录4211843的方法4212753为普通流而非phased：property35的callee
  在nullish选择及后续条件选择之前读取，call63仍拒绝跨区间引用恢复。
  独立源码`target.method((source.field ?? fallback.field) === other.field
  ? '' : alternate.field)`稳定复现默认编译的同类拒绝；去掉外层条件选择
  的两个控制样例通过。不能套用phased字段/接收者修复。
- 新normal_nullish_conditional_argument配对样例固定默认精确拒绝；O0完整
  输出，语法及896场景Node差分通过，2个负例分别改变callee顺序与nullish
  语义。默认拒绝不计恢复。临时移除joint候选空集早退未解决问题，已撤回；
  生产规则保持。后续需追踪普通流选择发现及Reference域的组合边界。
- 已恢复构建并通过新配对回归；证据`build/review/codex-big-normal-reference/`
  和`build/review/codex-big-call-next/third-reference.log`。没有全量big/RSS或
  暂停语料运行。整个big.abc目标仍未完成。

## 当前推进：懒加载模块的ArkTS导出语法（2026-11-14）

- record_tree在选择模块名称语法时纳入ModuleEnclosure::HasLazy；懒加载
  模块与已有ArkTS输出共用IdentifierName导出规则，保留import lazy，不以
  eager import替代。之前只有输出文件分类知道lazy，导出发射仍走JS字符串
  别名路径，导致官方解析拒绝；没有改变普通JS模块拼写。
- big记录4190413（Image.ets，105方法）重新完整生成，并通过官方es2abc
  --module --extension=ts --parse-only，退出0。此前734行字符串导出别名
  语法缺口已消除。这是原样输出的解析验证，不是Ark执行或全库验收。
- 懒加载集成回归新增导出必须为标识符的检查；既有真实lazy元数据、加载
  指令、错误phase拒绝和明确标注的Node eager适配差分继续通过。
  CMake构建通过，lazy_import_cli_test与lazy_module_test为2/2（2.45秒）。
  证据`build/review/codex-big-literal-call/lazy-*`及`big-lazy-syntax.log`。
  未恢复全量big/RSS或暂停语料，全库完成数不变；其他反编译拒绝仍待处理。

## 当前推进：链式调用中的对象字段恢复（2026-11-14）

- LiteralFieldForest的顺序投影保留consumer call自身边界，不再因结果被外层
  表达式内联而丢失对象构造终点。重验核对已记录的call/argument/callee及
  完整字段顺序，移除内层call必须单独登记顶层phase_compositions的表示条件。
  未放宽异常、效果或执行次数要求，无新增形状/参数数目规则。
- big记录4190413（Image.ets，105方法）现在manifest标记完整生成；此前
  方法4192245的call122/property101引用拒绝已解决。但不能算最终验收通过：
  官方es2abc --parse-only --extension=ts在734行字符串export别名处拒绝；
  Node不能直接检查ArkTS import lazy。后续需解决ArkTS导出拼写兼容性，
  不把manifest完整等同可编译或端到端完成。
- 新独立phased_literal_call_chain默认/O0均完整输出，通过各384场景Node
  差分与2个负例；覆盖callee/字段/then/catch getter及call异常、接收者、
  可选/falsy值和callee变更。原生字段测试增加嵌套调用、复制/拆块/重命名、
  错误call证据；200/201/400/800继续验证成本和精确预算。
- 构建通过，3/3相关回归11.13秒；最终字段回归1/1为1.48秒，编译源码
  9/9通过。证据`build/review/codex-big-literal-call/`，官方语法拒绝记录为
  `big-syntax.log`。未恢复全量big/RSS或暂停语料，未更新全库完成数。

## 当前推进：接收者副本身份恢复（2026-11-14）

- CallPlan与独立TreeOperands不再只沿属性基值的内联复制链匹配接收者。
  两层分别按需调用现有AnalyzeValueIdentities，一次索引全部复制/phi方程，
  查询共同身份；不改写源码别名、不删保存、不新增参数个数/寄存器/布局规则。
  保留StableReceiver约束，核对实际member.base子树，并保留原始隐藏receiver
  occurrence交给最终源码值流检查可用性、可变phi读取和执行位置。
- big记录4094282（RichTextRenderer，9方法）现完整输出，Node语法通过。
  独立phased_receiver_copy默认与O0均必须完整输出，通过各96场景Node差分
  及2负例；默认旧拒绝移为历史证据。不是全库计数，也未完成整个big目标。
- phi_call_test增加接收者侧1/200/201/400/800复制深度的候选身份检验、
  命名/计算属性、错误接收者及exact/少一work预算；几何规模work小于3倍。
  原源码基值篡改、引用种类篡改拒绝保留。正常IR复制压力用例只验证调用计划，
  完整phased生成/值流/运行验证由配对ABC承担，不能互相替代。
- CMake构建通过；相关6/6回归9.49秒，编译源码8/8为51.789秒；最终
  phi/call复测2/2通过。证据`build/review/codex-big-receiver/`。
  未运行全量big/RSS或暂停语料；其他CallReference及O0可选链缺口仍待恢复。

## 当前推进：保留接收者副本缺口定位（2026-11-14）

- 当前构建复查既有12个CallPlan定向记录：3956114与4045966完整，另外10个
  仍拒绝；这是选定集合，不是全库完成数。证据为
  `build/review/codex-big-call-next/stage-remaining/manifest.json`。
- 4094282记录的方法4094543现在明确为kReceiver：property1830的内联base
  copy1829读phi73，call1836的receiver是保留copy1831（同读phi73）。
  属性基值与接收者源码身份不一致，不能放宽为无条件SSA等价。
- 独立phased_receiver_copy配对样例稳定复现默认编译的同类kReceiver；
  try/catch合流后四参数调用会产生保留receiver副本，少参数变体通过。
  这是编译布局暴露的公共复制身份问题，参数数目不能作为生产恢复规则。
  O0版本完整输出且通过96场景Node差分与2负例；默认精确拒绝仍计为未恢复。
- 新配对测试通过（0.101秒），输入/编译器哈希、命令和独立顺序oracle已固定。
  没有改变生产准入；下一步需统一接收者副本与基值的身份、可用性和可变phi
  生命周期证明，并由最终源码流验证。全量big/RSS及暂停语料未恢复。

## 当前推进：选择分支入口的异常保存（2026-11-14）

- 修复EmitBlock先走branch快捷返回、漏发Before入口已认证异常保存的问题。
  保存仍在原entry执行，先于两种branch返回；表达式内嵌保存保持原拥有者。
  没有删除孤立表达式、放宽census或新增样本/图形准入，最终异常流、操作数、
  执行次数校验保留。仅调整既有线性遍历中的发射顺序，无新索引或复杂度。
- big记录4045966（CSStockCardView，56方法）现完整输出，Node语法检查通过；
  原方法4047196的expression303/origin379孤立保存已解决。只是定向结果，
  不更新全库完成数，也不代表整个big.abc完成。
- 独立phased_selection_stage配对样例在旧实现稳定触发相同孤立表达式拒绝；
  默认ABC修复后完整输出，通过1792场景Node差分及2个负例。覆盖嵌套catch、
  nullish/falsy值、getter/call/setter异常、重复读取与catch保存值。
  O0仍保留复制phi/nullish的精确CallReference拒绝，不计完成。
- CMake构建通过，相关原生/源码回归4/4（10.65秒）；既有编译源码6/6
  （52.161秒）；新增配对样例测试通过。最终big定向输出及syntax通过。
  证据`build/review/codex-big-call-next/stage-*`；未恢复全量big/RSS或暂停语料。
  剩余工作包括O0复制phi恢复及其他big拒绝；结构/函数体总门禁仍未完成。

## 当前推进：选择依赖组作用域接入（2026-11-14）

- CheckAll先完成候选依赖组，再一次索引共同源码拥有者。跨phi的纯测试消费
  通过实际consumer/root关系建立父边；局部顺序/异常证明保持，作用域失败
  撤回依赖父组及其子组。SelectionScopeTree支持显式父视图，不改写发现结果；
  反向编号/arena、明确父视图、循环拒绝及200/201规模测试通过。
- 对完整eager表达式，接入CompletedBefore证明后续外部读取；原始control
  binding只有入口branch，不能使用此完成证明。内外读取均继续由最终源码流
  检查，不按键值0、操作名称、寄存器或样本位置恢复。
- 新独立shared_optional_key默认ABC完整输出，并通过896场景Node差分；
  first的nullish值、各层getter、调用/后续读取异常、接收者和callee变更覆盖。
  错误提前读取及truthy回退负例被检测。O0仍保留复制phi/nullish精确拒绝。
- big方法4047196已越过CallPlan/kScope，进入最终TreeCensusError:1拒绝，
  expression303/origin379；记录4045966仍不完整，没有新增全库完成数。
  此计数拒绝未放宽，下一步检查实际源码树的来源对应。
- CMake构建通过；4/4相关回归最终10.72秒；既有5/5编译源码回归50.940秒；
  新共享键及三级可选链测试2/2复测0.893秒；git diff --check通过。
  证据`build/review/codex-big-call-next/groups-*`。未运行全量big/RSS或暂停语料。

## 当前推进：后续读取与依赖组边界（2026-11-14）

- big方法4047196的kScope证据进一步定位：prefix128是被保留的键值，其读取
  既包括较后的243，又包括待组合的内部143。当前ClosedScope逐组检查，只有
  122/159等已发布组的拥有者可见；允许后续读取后，内部143仍正确触发拒绝。
  不能把单独放宽这一检查当作修复。实验性接入已撤回，生产准入保持原状。
- 新增PhaseSnapshotReads::CompletedBefore：在包含全部异常边的共同LT支配树
  上查询真实Commit是否覆盖一个操作/phi入边读取。按phase建立完成索引，
  不依赖操作仍保留结果；无结果调用也有正常完成点。索引O(P+I)，查询O(1)，
  未新增逐值图遍历。它只是原图候选证明，尚未授权跨组源码移动。
- 新测试覆盖无结果的enclosure、普通/异常旁路、早读、同操作读取、phi入边、
  循环、反向编号、复制及exact/少一预算。200/201/400/800总构建work为
  48587/48830/97187/194387，bytes为166396/167228/332796/665596。
- 独立scratch源码复现big的共享键缺口：第一个参数为nullish选择、第二参数
  可选链使用键0，调用后再次读取other[0]；仍拒绝kScope。O0的复制phi问题
  与它不同，仍未解决。没有新增完整big记录，没有全量big/RSS或广泛语料运行。
- CMake构建通过，4/4定向回归3.80秒，2/2固定编译样例0.919秒，
  git diff --check通过。
- 证据`build/review/codex-big-call-next/scope-big.log`、`scope-probe.log`、
  `shared-key*`及`completion-*`。后续需同时建模选择依赖组的内部拥有者和
  外部保存读取，并保留最后源码流的身份、执行次数及异常验证。

## 当前推进：嵌套选择前缀的共同所有者（2026-11-14）

- IndexPhasePredicatePrefixes现在通过已检查选择树的最近共同祖先合并使用域，
  不再把父/子选择中的读取当作互不相容的终点。SelectionScopeMeet采用本地
  二进制提升LCA，无新依赖；按S个选择建表O(S log S)，查询O(log S)，另含
  OpId索引O(I)。内存/工作显式计费；无父节点的局部根不会跨缺口推断所有权。
- 这只是候选前缀所有者：实际执行位置、Reference、全部读取、异常状态与最终
  源码流仍由原证明检查。原发现轮数上限没有扩张，超出既有表示能力仍可拒绝。
- 新default配对样例已完整输出并通过784场景Node差分，测试改为必须成功。
  O0仍拒绝：当前选择族已发现，复制的phi进入后续nullish选择尚未发布；测试
  单独保留其精确拒绝，不计为成功。不能宣称已完成所有等价复制变体。
- big记录4045966不再在方法4046951失败，推进到后续4047196的作用域拒绝
  （call169/property115，gate kScope）；记录仍不完整，没有新增全库完成数。
- 反向编号/arena、分离树、兄弟节点、普通消费者、31/200/201/400/800规模、
  独立慢oracle及exact/少一预算通过。4/4相关原生/生成源码测试11.04秒；
  固定编译源码5/5通过51.265秒，更新后的default必须成功/O0精确拒绝测试
  单独复测通过。构建及git diff --check通过。
- 证据`build/review/codex-big-call-next/meet-*`；未运行全量big/RSS或暂停语料。
  下一步继续O0复制phi的nullish消费及实际后续方法的作用域拒绝。

## 当前推进：定位下一处嵌套可选参数缺口（2026-11-14）

- 当前CLI定向复查12个历史CallPlan拒绝记录：bytebuffer完整，其余11个仍拒绝；
  没有重跑全量或更新全库计数。证据`build/review/codex-big-call-next/current/`。
- 下一目标记录4045966、方法4046951：外层member callee在164，调用在214；
  中间168/180/192组成可选访问族。当前FindPhasedPhiSelections的探测结果保留
  192且parent=180，却未返回168/180；这定位到选择族发现/闭包问题，尚不是
  允许移动callee的证明。探测代码仅在build目录，未进入生产逻辑。
- 独立最小源码`target.method(first, source?.items?.[key]?.name ?? "", tail.field)`
  在default/O0均复现；去掉??仍失败。两跳命名/计算访问通过，三跳纯命名及
  四跳仍拒绝，不能通过增加固定深度或样本图形分支修复。
- 新配对fixture phased_nested_optional_call及784场景独立Node模型通过，
  错序callee getter与错误truthy回退负例被检测。新边界测试和已恢复的共享
  参数测试2/2通过；新fixture仍明确是拒绝证据，未计为反编译完成。
- 下一步追踪共同选择族发现与父子依赖闭包，恢复任意深度的真实所有权；保留
  getter、Reference、短路、异常及最终源码流证明。尚无新的生产修复。

## 当前推进：共享结果默认源码恢复（2026-11-14）

- ResultSavedEvaluation将原始placement、正常保存和组合替换接入默认求值规划；
  独立验证核对全部实际placement，森林、TreeFlow及语义检查消费相同保存索引。
  真实源码的读取可用性、保存身份、执行次数及异常状态仍重新验证。
- 修复变量恢复的证明时机：正常保存对应关系保留在保守流，执行次数等待共同
  初始化/值域求解后的实际完成边。没有将私有赋值一概视为不抛出；旁路、重复、
  不终止及少一预算反例仍保留，新增保守异常边不能提前通过计数的回归。
- big记录3956114（bytebuffer.mjs，133个方法）现在完整生成4,101行源码，
  source_status=0、source_complete=true，Node语法通过；原阻塞方法3958840已
  越过调用及打印拒绝。这里只确认定向记录，不将历史全量计数直接加一。
- 真实default/O0配对ABC均必须完整输出并通过各360场景Node差分；旧拒绝只
  留作历史证据。三个ISA的base/copy/split生成源码通过3,888场景及三类负例；
  原正常保存1,440场景差分继续通过。catch读取共享值的旧拒绝变体也通过完整
  树/语义/变量恢复；callee之后再次被读取的引用缺口继续拒绝。
- CMake目标构建通过；4/4固定编译源码回归64.557秒；相关原生/生成源码回归
  11/11通过（15.50秒），见同目录final-ctest.log。git diff --check通过。证据目录：
  `build/review/codex-big-saved-tree/`，目标输出为`big-solved/`。
- 未运行全量big导出/RSS或暂停的广泛语料；全库完成数仍使用最后一次全量
  验证基线。仍需推进其他拒绝及实例字段、全局变量、完整签名/函数体集成门槛，
  本记录完成不等于big.abc整体完成。

## 当前推进：共享结果保存进入组合规划（2026-11-14）

- 新增显式PlanResultSavedExpressions及独立VerifyResultSavedExpressions，在原有
  Composition中消费正常保存/残余前缀与共同读取可用性。共享结果仅拥有一次
  kPredicateSnapshot赋值边，其余使用保持绑定读取；普通单用值融合入口未放宽。
- 原有事件顺序、必须到达路径、真实handler和剩余前缀继续证明。复制寄存器及
  纯跳转拆块通过；额外getter或不同handler拒绝。FuseSemantics删除数值OpId
  次序条件，交由已有CFG坐标/事件顺序负责；Build的编号遍历仍是既存构造限制。
- big方法3958840形成1根3边：145/use148及150/use150内联，153/use151保存。
  最小默认样例5/8/11形成对应方案；两者均经过重新构建的独立方案验证。
  当前只是明确的组合方案，尚未接通完整树/默认发布，没有新增完整big记录。
- 三种ISA profile的真实字节码导入正反例通过；删除根、重复边、漏掉保存边、
  把共享保存改为普通inline等篡改拒绝。exact/少一预算和提议边乱序覆盖。
- CMake相关目标构建通过；5/5定向原生回归6.166秒，4/4固定编译源码回归
  52.285秒，1,440场景正常保存Node差分及git diff --check通过。新增边乱序测试
  单独重建复测通过。证据：`build/review/codex-big-saved-composition/`。
- 下一步将此方案与正常结果保存一起接入求值验证和表达式森林，实际生成树
  必须重新验证投影后的所有读取、赋值次数及异常状态；不能绕过旧验证直接
  发布。未运行全量big导出/RSS或暂停的广泛语料。

## 当前推进：共享结果首次保存的原始读取可用性（2026-11-14）

- 新增PhaseSnapshotReads：使用现有LT支配算法分析包含异常边的完整原始CFG，
  一次汇总规范值的读取区间，O(1)查询候选eager保存位置是否覆盖所有读取。
  同一操作按操作数顺序处理，phi需求定位到真实incoming边；正常结果Commit
  必须支配候选位置。寄存器别名统一索引，不依赖OpId/块编号顺序。
- 这仅是原始读取可用性候选证明。组合后的嵌套读取、效果/次数/Reference和
  异常检查点仍须由组合规划与最终源流证明，不能据此单独移动或重复表达式。
  当前默认规划尚未消费此索引；多用值拒绝保持，没有新增完整big记录。
- 实际big方法3958840的153/use151及最小默认样例11/use17均通过候选证明；
  big的receiver生产者143/use149拒绝，因为另有更早读取。所有探测仅在build下。
- 原生覆盖真实copy别名、反向编号、同操作第二次读取、正常/异常绕过、phi边、
  循环及200/201/400/800、exact/少一预算。四种规模工作量46187/46418/92387/
  184787，预算字节159996/160796/319996/639996；没有逐值图遍历。
- CMake相关目标构建通过；4/4定向原生回归4.256秒、默认/O0编译边界通过，
  git diff --check通过。证据：`build/review/codex-big-snapshot-reads/`。
  未运行全量big导出/RSS或暂停的广泛语料。下一步把候选与正常保存状态接入
  组合规划，显式保存共享结果，继续用完整树验证实际保存和读取位置。

## 当前推进：正常保存下的剩余前缀状态（2026-11-14）

- BuildExceptionPrefixSnapshots先重证给定正常保存方案，再通过原有规范快照算法
  建立剩余throw前保存表；与完整异常状态使用不同的类型，未证明槽不被移除。
- PhaseCorridors新增显式正常保存构造入口：同handler及剩余前缀比较仍严格，
  HasCatchCopies/NeedsLocalStage仅表示剩余本地保存。原有默认入口与多用值/
  Reference/效果顺序检查未放宽；失败的方案证明成本也计入调用预算。
- 实际big方法3958840的ops145/150/153/157均无剩余前缀并兼容同一handler；
  producer145/150可进入顺序证明，producer153在use151仍因共享结果被拒绝。
  默认优化最小样例producer11/use17同样仍拒绝；另一handler的op19保持不兼容。
  因而下一步必须实现经共同可用性/顺序证明的首次用值保存，而非再删catch检查。
- 正反编号、循环、部分未证明槽、不同handler、原始快照仍不同、200/201/400/800、
  exact/少一预算、无效方案及失败成本检查覆盖。默认恢复尚未消费该新入口；
  没有新增完整big记录，也没有全量big导出或RSS复测，暂停广泛语料未恢复。
- CMake相关目标构建通过；3/3定向原生回归4.546秒、默认/O0编译边界0.768秒、
  1,440场景Node差分及git diff --check通过。证据目录：
  `build/review/codex-big-result-prefixes/`。

## 当前推进：正常保存的完整树对应与运行差分（2026-11-14）

- ExceptionTreeInput现在可显式携带正常保存方案和真实entry。FunctionTree构造消费
  新森林入口，TreeFlow独立重证方案并从实际操作placement剥开赋值链，恢复原始
  RHS；不信任森林返回的节点列表。私有catch槽绑定与普通结果临时绑定分别登记。
- 原始操作数/来源校验适配正常保存，每个原始throw覆盖到正确的物理赋值，源流
  继续验证OriginalResultDefinition、正常完成次数和准确到达值。部分/整组旧保存
  只消费剩余前缀；正常值包装与原有前缀共用已验证的value对应。
- 三种profile的getter/call例均通过完整函数树构造、fresh TreeFlow、语义检查及
  实际打印。Node对6个生成函数的1,440场景全部通过；延迟保存、提前覆盖旧值、
  错误捕获初始化异常三个反例分别被168/288/720场景检出。参数槽替换、错误RHS
  交换和给定方案缺少写入均拒绝。
- 这是显式路径的端到端证据；默认调用入口仍未选择正常保存。big目标的共享结果
  多用值/成员Reference求值归属尚未接通，不能计为新增完整记录。下一步应在求值
  规划中使用已证明的保存状态，保持普通用值可用性和receiver后再启用默认fallback。
- CMake重建相关生产依赖、8项原生测试及abc_structure目标通过。8/8原生回归
  20.441秒、4/4固定编译源码回归51.126秒、Node差分及生成模块语法检查通过，
  新增CTest已注册，git diff --check通过。
  证据：`build/review/codex-big-result-stage-tree/`。暂停广泛语料未恢复，没有全量big
  导出或RSS复测，不能替代最近74997b03的完整记录验收。

## 当前推进：正常保存接入表达式森林（2026-11-14）

- 新增显式BuildResultStagedExpressionForest草稿入口：先重证结果保存方案，在各类
  操作lowering完成后统一包入正常赋值，返回forest及物理保存ExprId对应。原有
  默认入口不启用正常保存；最终源码发布链路尚未接通。
- 原始copy和共享前缀组都按已证明的正常保存所有权过滤；未证明槽保留旧路径。
  整组替代时保留空placement，不创建无主来源节点。私有槽所有权用索引表查询，
  不逐生产者/逐copy扫描写入。MemberCall的真实property消费标记Reference并拒绝
  值赋值包装，不能损坏receiver。
- 新增由真实字节码导入的1202/1206/1301 getter/call例，检查两次正常保存替代
  两处throw前保存，catch提交仍保留；缺少写入拒绝、撤回证明恢复旧保存。完整
  森林构造的exact/少一字节和工作预算均覆盖；混合及整组过滤另有构造测试。
- 下一步须将草稿接入TreeEdgeFlow/原始操作数对应：剥开外层正常保存识别原结果，
  登记OriginalResultDefinition，并将每个原始throw关联到相应物理赋值。之后才可
  接通共享用值/Reference求值归属及默认恢复。当前无新增完整big记录。
- 编译修改单元/原生测试、重建静态库并重新链接目标后，5/5定向原生回归7.893秒、
  4/4固定编译源码回归50.241秒和git diff --check通过。
  本轮证据：`build/review/codex-big-result-stage-forest/`。未运行全量big导出、全量
  构建或RSS复测；暂停广泛语料未恢复。

## 当前推进：正常结果赋值节点构造（2026-11-14）

- 新增内部ResultStageExpressions构造器，消费已验证的物理保存索引，将原始结果
  RHS包入私有catch槽赋值，并返回按物理写入索引的唯一ExprId。原RHS不复制，
  多槽按内到外构造；构造容量由调用方预先准入。
- Reference消费位置不能替换成赋值的普通值，明确拒绝；缺失/重复生产者、错误
  catch绑定身份及容量不足均拒绝。无保存的Reference保持原表达式。
- 这是表达式节点构造组件，还没有接入默认ForestBuilder/TreeEdgeFlow；接下来须
  同时剥离对应旧throw前保存、建立正常结果的原始定义及每个throw覆盖关系，才能
  运行实际恢复。不能把该构造器的原生测试当成big反编译完成或源码运行差分。
- 已重新编译/链接使用新增头的原生测试，3/3定向回归1.289秒通过；正反编号、多槽、
  空保存、重复/遗漏/Reference/错绑定/容量反例及200/201/400/800、exact/少一预算通过。
  git diff --check通过。
- 本轮证据目录：`build/review/codex-big-result-stage-expressions/`。完整记录数尚无增加，
  未执行全量big导出、全量构建或RSS复测，暂停广泛语料未恢复。

## 当前推进：正常保存到原始copy的对应索引（2026-11-14）

- IndexExceptionResultStages先独立重证给定方案，再按producer/slot产生确定顺序的
  物理写入、按操作索引的范围和按原始ParallelCopy索引的保存引用。多个throw需求
  可共用同一写入；未证明、无需求及无staging槽的copy不被替换。传送别名按已有
  规范值解析，源码生成与原始流对应可各自重建同一个索引。
- 实际big方法3958840的copy4至8引用producer6/Commit13，copy9引用producer153/
  Commit307；默认优化最小样例copy0至2引用producer1/Commit3，copy3引用producer11/
  Commit23。索引包含原图验证，仍不是实际输出或运行差分。
- 正反编号、方案写入重排、传送别名、部分未证明槽、循环及200/201/400/800、
  exact/少一预算均有原生检查。索引额外工作O(I+P log(W+1)+W log(W+1))，无逐槽
  图遍历；200/201/400/800含验证工作129823/131067/284760/620021。
- 默认生成器尚未接入该对应索引；下一步据此发出唯一的正常赋值并保留每个原始
  throw的源流覆盖关系，之后再处理共享用值归属。没有新增完整记录，未恢复暂停
  广泛语料，也未执行全量构建、big导出或RSS复测。
- 编译修改单元/测试、重建静态库并重新链接测试和abc_structure；3/3定向原生回归
  0.880秒、默认/O0编译边界0.724秒及git diff --check通过。
  本轮证据：`build/review/codex-big-result-stage-index/`。

## 当前推进：正常结果保存的源流验证（2026-11-14）

- 源流异常保存验证已支持OriginalResultDefinition，核实真实Commit、规范结果、
  私有绑定、正常完成/保存/throw的支配关系，以及各throw准确的到达定义和handler。
- 公共双向边界分析证明保存次数；正常完成与写入同节点、同一结果多槽、声明化、
  循环和节点反向编号均有测试。跳过/重复/无限绕过保存、错值、错handler、缺失
  Commit及覆盖均拒绝。定义消除仍保留这些异常状态写入。
- 200/201/400/800及精确预算边界通过；当前生成式保存链不支持其他结果边界穿插，
  属于明确的实现表示缺口，不把它当作语言限制或一般移动许可。
- 已重新配置CMake、编译修改的生产单元和新测试，重建静态库并重新链接定向目标。
  8/8定向原生回归20.12秒、4/4固定编译源码回归50.64秒通过，git diff --check通过。
  验证证据见 `build/review/codex-big-result-source-flow/`。
- 默认生成器尚未发出正常结果保存，下一步接入表达式归属和原始流对应，保留成员
  Reference及普通用值证明。没有全量构建、big导出或RSS复测；暂停广泛语料未恢复。
  最近全量验收仍为74997b03的12,327完整/1,592拒绝/55非执行，本次无新增完整记录。

## 当前推进：正常提交方案的独立验证（2026-11-14）

- 新增VerifyExceptionResultStages，消费给定写入而不重建候选；验证图/CFG revision、
  entry、规范结果与真实Commit，再用公共求解器重证每个throw需求。遗漏、重复、
  提前写入、错误值及撤证后仍发布写入都拒绝；合法重排及保守撤回允许。
- 同时反向块/操作编号、循环、200/201/400/800和构建/校验独立exact预算测试通过。
  big.abc方法3958840及默认优化最小样例均通过给定方案验证，删除结果写入均拒绝。
- 重新编译规划/校验与原生测试，重建静态库并链接定向目标。3/3原生回归6.682秒、
  默认/O0编译边界3.929秒通过。证据目录：
  `build/review/codex-big-result-stage-verification/`。
- 尚未接入默认源码生成，完整数仍为74997b03的12,327；没有全量big导出、全量构建
  或RSS复测，暂停广泛语料未恢复。下一步须为源树建立区别于Before保存的正常提交
  身份，并保持成员Reference、结果可用性、正常完成次数和异常到达状态。

## 当前推进：正常结果保存规划及批量定义证明（2026-11-13）

- 新增ExceptionResultStages：使用原始Commit放置私有槽写入，用共同稀疏活跃性/
  到达定义同时检查所有throw状态。缺失、竞争或无放置方案的槽明确Unproven。
- big.abc方法3958840的slot0在原图上证明通过：value16在Commit13保存，
  value44在Commit307保存；默认优化最小样例也通过同类原图证明。尚未接入
  表达式归属和源码生成，仍拒绝完整输出，不能视为新增完整恢复。
- FlowDefinitionIndex支持同一点多个定义，incoming查询保持旧值，outgoing
  获得新值；消除了初版串联槽写入造成的二次活跃性增长。200/201/400/800
  正序工作量120379/121572/264684/577481；反向编号、竞争来源、循环、精确
  预算与少一预算检查通过。直接字面量/入口/phi来源仍是明确的规划表示缺口。
- 重新配置CMake，编译新增规划及公共flow_liveness/flow_definitions，重建静态库，
  重新链接6项原生测试与abc_structure。6/6定向原生回归18.68秒通过；默认/O0
  共享调用边界0.725秒通过。未作全量构建、big导出或RSS复测，暂停广泛语料未恢复。
- 证据：`build/review/codex-big-result-stages/{tests.json,native.log,metrics.log,catch-values.log}`。
  当前完整计数仍以74997b03验收为准：12,327完整/1,592拒绝/55非执行。下一步
  将这些已证明的正常提交与共享结果赋值接入源表达式，再做独立源流验证。

## 当前推进：可查询异常快照与正常完成更新边界（2026-11-13）

- 已实现类型化 `ExceptionSnapshotIndex`，保留去重后的槽/规范操作数内容；既有
  编号比较入口共用原算法，未放宽融合条件，也不为旧入口新增内容表分配。
- 实际bytebuffer方法3958840确认同一个slot0由value16（producer6）变为
  value44（producer153）。更新须发生在内层调用正常返回之后、外层调用之前；
  内层调用抛出必须保留旧状态。公共索引本身不构成移动或源码发布证明。
- 重新编译生产exception_copy_emission及两个定向原生测试，重建静态库并重新
  链接abc_structure。exception_copies 0.015秒、phase_composition 2.517秒、
  编译共享调用边界0.103秒全部通过。前两者包含槽置换/别名/类型区分、精确预算
  与0/1/200/201/400/800规模检查；详见call-references.md末节。
- 本轮没有全量big导出、全量构建或RSS复测，当前完整恢复计数仍以下方74997b03
  验收为准（12,327/1,592/55）。暂停的广泛语料未恢复。下一步仍是保存赋值的
  表达式内集成与逐throw到达状态证明。证据：
  `build/review/codex-big-catch-snapshot-index/{tests.json,catch-values.log}`。

## 当前推进：共享调用参数与异常保存状态（2026-11-13，复现与语义测试已建立）

- 在74997b03上复现3958840/PC385：嵌套调用结果既作参数又在正常/异常后续使用。
  PhaseCorridors确认uniform staging下，前面三个throw点与外层调用的保存快照不同，
  且嵌套结果不满足单次使用融合条件；不能仅放宽多次使用或SameCatch检查。
- 新默认/O0配对样例均复现同类CallReferenceError1；360场景Node源码模型及
  3种错误实现检测通过。新增边界测试通过（0.067秒），两变体仍拒绝完整输出，
  不计为恢复；未来完整输出必须通过同一运行oracle后才被测试接受。
- 生产代码未改动。当前验收仍为下节12,327完整 /1,592拒绝 /55非执行。
  下一步需要在共同分阶段表达式模型中证明正常完成时的保存赋值、各throw点的
  到达定义以及callee/receiver/效果顺序。证据与具体契约见
  [call-references.md](call-references.md)末节；没有恢复暂停的广泛语料测试。

## 循环内共享后缀的标签区域（2026-11-13，Codex，已验收）

- 正常ValueIR的结构化/转发/switch尝试拒绝后，可使用共同自然循环投影与多入口
  标签布局。循环body分别进入自己的区域，原始边保留前缀身份；嵌套循环合成出口
  使用LoopId，不能冒充ABC EdgeId。循环头声明不会因标签锚点而移到循环外。
  新鲜原CFG派生投影、身份映射检查及独立标签计划校验共同验证；源码和TreeFlow
  保留相应循环来源与一次phi传递。异常投影没有绕过原有检查。
- bytebuffer记录3956114越过方法3958728的控制归属错误，推进到方法
  **3958840 / PC385，CallReferenceError1**。该记录仍拒绝完整输出。
- 全量big.abc **13,974记录：12,327完整 / 1,592拒绝 / 55非执行**。
  相对上一已验收1a3149d8输出 **+2 / -0**：3841110 gesture/context/instance、
  12531197 NfcLandingUtils。**旧12,325份完整源码逐字节一致**，全部13,974条
  结构元数据和声明逐字节一致，所有发布源码语法通过。
- 当前验收目录：`build/review/codex-big-loop-forward/final-validation/`。
  导出/合并/语法 **368.7秒**；仍未达到整轮开发五分钟目标。
  三导出进程峰值RSS之和713,736,192字节，编排127,778,816字节，
  保守上界 **841,515,008字节**，低于1,000,000,000字节。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `8e4b259bb30d36f9cb5141d707fe19f08f05dc7781d55fbb98dfb029d713f3d8`。
- 固定回归 **81/81，187.49秒**；编译源码差分 **3组，54.570秒**。
  解码源码差分64图变体、6,400场景及64负向变异通过；覆盖零/多次循环、条件及
  调用抛错（包括undefined）、复制/拆块、phi结果和词法单元。原生覆盖嵌套、无正常
  出口循环、真实循环投影反向编号、错误body/锚点/合成出口、前缀越界、精确构建/
  校验预算及1/200/201/400/800规模；最终补充原生检查通过1.01秒。
  这些Node/结构验证不等于Ark/device或整应用执行验收。
- comparison.json、big-final-summary.json、test-evidence.json记录验收；分片文件
  与最终输出核对同inode后清理，可重建静态库已恢复。暂停的广泛语料测试未恢复。
  设计与条件审查见[forward-regions.md](forward-regions.md)及
  [shape-restrictions-audit.md](shape-restrictions-audit.md)。后续继续处理bytebuffer
  下一处调用引用失败；big.abc及当前端到端恢复门禁尚未完成。

## 调用参数中的词法赋值结果（2026-11-13，Codex，已验收）

- 词法写入通过共同赋值值模型恢复 RHS 结果；延迟初始化声明在求值提案前登记，
  保留 TDZ、receiver、写入时机和异常归属。已证明初始化的无用读取可省略，
  但成对读取/检查和迭代器清理证明需要的观察继续保留。普通事件时钟与该证明一致。
  分阶段调用引用组合使用共同事件树，不再要求存在选择或字面量表达式。
- 实际 bytebuffer 记录3956114从方法3957664/PC848推进到方法3958728，
  当前拒绝原因为 ControlError3 / ControlOwnershipError0（节点79、弧108重复归属）。
  **该记录及 big.abc 仍未完成**；下一步处理共同控制流归属，不能添加样例形状补丁。
- 全量 big.abc **13,974记录：12,325完整 / 1,594拒绝 / 55非执行**。
  相对4b9c0efc **+1 / -0**，新增11175954 DTCameraComponent；359份旧完整源码变化。
  全部13,974条结构元数据和声明逐字节一致，发布源码语法全部通过。
- 验收目录：`build/review/codex-big-bytebuffer-next/final-validation/`。
  导出、合并和语法检查371.5秒，尚未达到整轮开发五分钟目标。
  三导出进程峰值RSS之和696,352,768字节，编排127,664,128字节，
  保守上界 **824,016,896字节**，低于1,000,000,000字节。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `7578f92b4507227e6a3fb16a51e3832c4c26d22684371114aad33224942af605`。
- 固定回归 **81/81，185.69秒**；编译源码差分 **3组，52.718秒**。
  新默认/O0样例各408场景及3种负向变异通过，覆盖 getter/callback 替换捕获值、
  RHS与后续参数抛错、TDZ、选择和可选调用。原生4组通过，最终相关2组复测通过，
  含1/200/201/400/800规模、复制、精确预算与证明变异。
  实际 transformData 200场景和计数器182场景前后源码比较通过。
  Node源码差分与前后源码比较不等同于ABC/Ark或整应用语义验收。
- 首轮整包+1/-3未接受；修复省略读取的普通事件计数及成对读取/检查归属后，
  三条回退均消失。首轮输出和日志保存在相邻`initial-validation/`，编译样例曾发现
  的清理观察遗漏也已修复并保留失败日志。广泛语料测试仍暂停。
  设计及条件审查见[call-references.md](call-references.md)和
  [shape-restrictions-audit.md](shape-restrictions-audit.md)。

## 嵌套共享赋值的可用性（2026-11-13，Codex，已验收）

- 共同求值构建按原 eager UseId 顺序维护表达式分量的外部读取约束；外层表达式
  不再把内部赋值移到其另一个读取之后。内部重复读取随分量移动，不增加限制。
  有预算的并查集/左偏堆提供线性存储、O((operations+uses)log(uses+1))工作；
  原事件顺序、首次读取、callee/receiver、异常和值流独立校验保持。
- 实际bytebuffer记录3956114从方法3957552/PC284推进到3957664/PC848；
  **该记录仍拒绝完整输出**。单独family草稿缺少捕获上下文，未当成运行证明。
  新默认/O0编译样例旧CLI拒绝、新CLI完整输出，各1,200运行场景及4种变异通过。
- 全量big.abc **13,974记录：12,324完整 / 1,595拒绝 / 55非执行**。
  相对917d4ed1：**+0 / -0**；32份旧完整源码放置变化，12,292份逐字节一致。
  **全部13,974条结构元数据与声明逐字节一致**，所有发布源码语法通过。
  没有把方法级推进宣称为整记录或big.abc完成。
- 当前验收输出：`build/review/codex-big-bytebuffer/final-validation/big-final/`。
  导出/去重/合并/语法共 **370.8秒**；仍未达到整轮开发五分钟目标。
  三导出进程峰值RSS之和709,869,568字节，编排峰值127,598,592字节，
  保守上界 **837,468,160字节**，低于1,000,000,000字节。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `c39c70474138fa5e3aa27b4b963af0151b7464acc7dceb72dc950134aa242f7c`。
- 固定回归首轮80/81，186.59秒；唯一失败是独立更新语句的prefix→postfix
  变异已无可观察差异。改为缺失更新、反向更新及旧值污染后该项复测通过0.68秒，
  81个固定测试均有通过证据；保留首轮失败日志。原生evaluation_plan_test通过
  嵌套/内部/外部读取、外来效果、错误移动、精确预算及1/200/201/400/800规模。
  另修正已在917d4ed1复现的过期CrossBlock断言，验证原UseId跨走廊内联。
- 编译源码差分3组通过，53.205秒。最终整包7份MD5实现14,448场景、5个计数器
  方法910场景的前后源码比较通过，含getter/setter、捕获对象替换、转换及抛错；
  这是旧新已生成源码的回退检查，不是独立ABC/Ark或整应用语义验收。
- 证据：上述目录的comparison.json、test-evidence.json、source-changes.diff、
  md5-compare.log、counter-compare.log及big-final-summary.json。去重分片已核对
  与最终文件同inode后清理；可重建静态归档已恢复。设计见
  [expression-snapshots.md](expression-snapshots.md)。剩余调用引用组仍270条；
  后续继续处理bytebuffer下一处引用失败。暂停的广泛语料测试没有恢复。

## 分支内部普通表达式域（2026-11-13，Codex，已验收）

- 普通求值调度、独立正向验证和表达式树构建共同使用原CFG走廊的执行坐标，
  保留原UseId、单次观察、真实phi拷贝边界及完整效果顺序；不再把无观察的控制
  跳转当作语言效果。等价拆块和物理倒序都不需要新增opcode/寄存器布局匹配。
- 新普通输出候选必须已拥有完整原分支森林；既有LiteralPlan保留独立暂存契约。
  同phi结构子分支随实际父表达式登记，再由独立发现/覆盖校验重建身份。
  未放宽callee/receiver、效果、异常和源树校验；未实现任意未提交嵌套调用的暂存。
- 全量big.abc **13,974记录：12,324完整 / 1,595拒绝 / 55非执行**。
  相对c8f479b3：**+11 / -0**；33份旧完整源码变化，12,280份逐字节一致。
  **全部13,974条结构元数据与声明逐字节一致**，所有发布源码语法通过。
  新增包括axios/toFormData及多项panel/picker/CashierContext记录；明细见comparison.json。
- 当前验收输出：`build/review/codex-big-next-reference/final-validation/big-final/`。
  三分片导出/逐字节去重/合并/语法共 **373.2秒**，尚未达到整轮开发五分钟目标。
  导出进程峰值RSS之和714,817,536字节；连同编排进程峰值127,270,912字节，
  保守上界 **842,088,448字节**，低于1,000,000,000字节。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `f7891f7d1453d418d1930caecae0e3d90685378294a608c938fe1c44ea4bae74`。
- 固定回归 **81/81，184.13秒**；编译源码差分 **3组，52.415秒**。严格原生
  40变体覆盖复制/改寄存器、拆块、200/201/400/800规模和外来debugger拒绝；
  坐标测试覆盖物理逆序、闭环、外部入口、phi拷贝及精确预算，原UseId变异被拒绝。
  默认/O0新样例各5,824场景/4种变异通过；最终整包中的实际3917087回调与原
  指令顺序对照3,724场景通过。类初始化/观察/捕获3,228场景通过。不声称Ark或
  整应用执行验收。
- 首轮80/81和10个编译样例退步未接受：已修复倒序表达式构建、同phi子分支
  登记和过宽未证明候选的问题；失败与最终通过日志均保留。诊断可执行文件清理，
  源码/日志保留；已核对字节后去重输出，临时移除的可重建静态归档现已恢复。
- 设计/复杂度见[normal-expression-domains.md](normal-expression-domains.md)。剩余
  最大调用引用组270条；big.abc尚未全部完成，暂停的广泛语料测试没有恢复。

## 原始phi输入的赋值结果恢复（2026-11-13，Codex）

- 将既有赋值结果模型扩展到原正常出边的phi输入：保存原UseId、store和RHS身份，
  通过共同PhiTails、求值所有权、效果顺序和独立TreeFlow验证，生成赋值表达式。
  不新增SSA结果、样本/opcode序列匹配或虚构函数体；成员callee/receiver检查不放宽。
- 全量big.abc **13,974记录：12,313完整 / 1,606拒绝 / 55非执行**。
  对比`544c1033`：**+1 / -0**，新增记录14779240，其方法14779665的fallback
  写入现在可作为原调用参数；339份旧完整源码变化，11,973份逐字节一致。
  全部变化/新增记录的结构元数据和声明均逐字节一致；所有发布源码语法通过。
- 当前验收输出：`build/review/codex-big-call-reference/phi-final-v2/big-final/`。
  导出/合并/语法共 **338.3秒**；三分片反编译进程峰值RSS之和
  **741,392,384字节**，低于1,000,000,000字节。未达整个开发迭代五分钟目标。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `84d53d30e7a87abb7d56a4d63839e75f6ad6e858b1515f9837ae8dbc5680ae65`。
- 首轮整包曾出现14975586预算退步，未接受：小方法未放置的提案反复按半个
  剩余额度计费，耗尽整个family预算。现在在已成功计数的阶段后提前报告未放置
  提案的精确工作量；未知子阶段失败仍保守计费，资源错误继续传播。新测试检查
  同一失败提案在不同充足额度下的工作量一致；最终整包已消除该退步。
- 固定回归 **81/81，200.42秒**；编译样例差分 **3组，68.680秒**；新增原生/
  源码测试 **2/2**。16个成功变体和48个反例覆盖200/201复制、拆尾块、原参数/
  调用结果、额外观察、插入效果和不同phi输出；删除写入的树变异被独立校验拒绝。
  生成源码 **9,408运行场景、4种变异**通过；最终实际回调与原指令顺序对照
  **3,200场景**通过，含width/height和异常顺序，不声称Ark/整应用运行验收。
- 详细模型/复杂度见[selection-arm-sequences.md](selection-arm-sequences.md)。
  仍未实现任意多输出分支序列；单表达式copy bundle等既有表示限制仍在。
  当前最大拒绝组仍为调用引用280条，后续继续恢复共同表达式/控制模型。
  big.abc尚未完成；没有恢复暂停的广泛语料测试。

## 分支内多个表达式的效果覆盖（2026-11-13，Codex）

- 在既有SelectionArmCoverage中实现多根效果集覆盖，操作/phi共同所有权树的
  Euler区间检测重复与祖先重叠，再核对原支配区域的事件数和范围；原单根查询
  复用共同检查且不分配查询临时存储。不是按opcode、寄存器或单块布局恢复。
- 这是集合证明，不证明顺序、单入口、输出值或可打印性。正常臂的发现、
  有序SequenceExpr构造与独立TreeFlow消费仍待接入，不能据此放宽成员Reference。
  实际14779665的fallback由原Op16模块检查和Op32属性写入完整覆盖，两个原入口
  edge0/edge3均通过；诊断中的ID未进入生产语义。
- 新测试36变体覆盖复制、拆块、反向布局、phi输出、保留结果与200/201/400/800
  个调用/写入对；漏事件、重复根、同计数祖先重叠、外来根、越界ID和精确预算
  均有检查。详细复杂度和证据见[selection-arm-sequences.md](selection-arm-sequences.md)。
- 扩大相邻回归发现旧位置oracle未处理OptionalContinuationSyntax；改动前覆盖
  算法同样在该处崩溃。测试现在显式校验续接中的原prefix、receiver和外层范围，
  并检查实际logical投影的运算符，未删除位置/语义断言。
- 原生/源码运行差分 **10/10通过，24.21秒**。验收日志：
  `build/review/codex-big-call-reference/coverage-acceptance.log`；
  构建日志`coverage-acceptance-build.log`，规模数据`coverage-final-scaling.log`。
  macOS原归档工具磁盘不足后使用本机LLVM生成同格式库，见`archive.py`。
- 尚未新增完整big记录；最后整包验收仍为12,312完整／1,607拒绝／55非执行。
  本组件未进行新整包/RSS验收，也未恢复暂停的广泛语料测试。

## 调用引用拒绝的分支写入缺口（2026-11-13，Codex）

- 基于`544c1033`的281条调用引用拒绝：271条跨区域保存、8条多次使用、
  2条callee非属性结果；这是placement分类，未声称同一修复覆盖全部271条。
- 对记录14779240／方法14779665作隔离诊断，确认参数的fallback同时产生
  属性写入与phi值。写入仍是root语句，普通selection-arm表达式覆盖证明
  不能包含该效果，因此前置成员Reference保留拒绝；没有放宽检查。
- 独立原CFG前缀模型与候选原生表达式对照 **1,428场景通过，4种变异检出**。
  仅验证表示可行性，不是反编译输出／整方法／Ark设备验收。引擎未修改，
  完整记录数仍为12,312，本轮无新增完整记录，也未重跑暂停的广泛语料。
- 具体义务及后续实现边界见[selection-arm-sequences.md](selection-arm-sequences.md)；
  诊断、原指令和oracle位于`build/review/codex-big-call-reference/`。

## 前向区域正式启用与big.abc增量验收（2026-11-13，Codex）

- 接续 `1fae4242`，BuildControlPlan在既有结构化/转发/switch路径失败后启用
  正常单入口DAG前向区域回退。成功旧路径不变，循环/投影保留原拒绝，资源/工作
  预算错误继续显式传播。不会复制共享效果或丢弃phi出边。
- 全量big.abc **13,974记录：12,312完整 / 1,607拒绝 / 55非执行**。
  对比`9504fef9`：**+17 / -0**，原有12,295份完整源码全部逐字节一致；
  新增17条结构元数据/声明也全部一致。所有发布源码语法检查通过。
  当前输出：`build/review/codex-big-control-owner/final-validation/big-final/`。
- 导出/合并/语法共 **340.2秒**；三分片反编译进程峰值RSS之和
  **718,258,176字节**，低于1,000,000,000字节。未宣称整个开发迭代已低于5分钟。
  Input SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`；
  CLI SHA256 `0b34fce5cf9935f7c501ff11f3f76c2594bfbe8f8664d47c322bc906a222c286`。
- 固定回归 **81/81，186.23秒**；编译样例差分 **3组通过，58.305秒**。
  位置JSON工具新增RegionOrigin/BlockExitOrigin显式序列化，32个前向源码变体
  同时检查区域位置输出；初次扩大构建暴露的遗漏已修复后完整重跑。
  控制测试改为验证合法共享区域回退；原结构化候选的不成立postdom证明及诊断
  路由仍单独测试，不放宽epsilon转发语义。
- 实际新增getBooleanValue（方法5987786）按原始指令CFG对照，
  **13,248受控场景及删除break变异**通过，覆盖属性访问、接收者、值类型及
  throw undefined。不是Ark/设备或整应用执行验收。其他新增记录的验收依靠
  引擎独立语义校验、通用控制/源码差分及全量语法，不声称逐应用运行。
- 8个O0可选调用边界仍无输出，当前确认为GuardedMember打印拒绝；manifest/test
  记录准确cause/method/site，未来完整输出必须通过原运行oracle，不计为新增。
  后续优先处理CallPlanError引用保存（当前281记录）、决策前缀与异常完成缺口。
- 证据：`final-validation/comparison.json`、`big-final-summary.json`、
  `gain-inventory.json`、`getBooleanValue.instructions.txt`、`actual-runtime.log`；
  `fixed-final.log`、`enable-compiled.log`。哈希/同文件检查后清理64,884个分片链接、
  去重64,833份相同文件，保留全部新源码和差异证据；未修改输入或暂停的广泛语料。

## 前向区域入口前缀与声明作用域（2026-11-13，Codex）

- 接续 `8e89a472`。隔离诊断确认3916919的`$binding0`和10136395的`$local9`
  在标签包装内声明、在共享后续区域读取，触发TreeStructureError::kScope。
  原始入口环境分配先于控制转移，不应被附加标签块缩短声明可见范围。
- 新增正常基本块线性前缀分段：在该块起始的标签包装之前发表原前缀，在包装内
  发表控制转移及原边赋值。每块只发表一次，不跨原操作、控制边、异常或循环，
  不提升有条件初始化。TreeFlow独立消费前缀和余下操作；原有单元身份、TDZ、
  capture/lifetime检查保留。这不是任意作用域之间移动声明的通用授权。
- 源码测试扩展为32变体（复制0/1/200/201、拆块、phi、跨标签读取词法单元），
  **2,304场景/32删除break变异**通过，错误目标/来源/phi赋值顺序拒绝保持。
  针对性CTest **10/10，6.04秒**；编译样例差分 **3组全部通过，50.287秒**。
  证据：`build/review/codex-big-control-owner/prefix-final-test.log`、
  `prefix-runtime.json`、`prefix-compiled.log`及`prefix-final-build.log`。
- **正式回退仍未启用，已验收big.abc计数不变**。实验9条记录中，完整输出为
  4827216、8403699、10136149；仅将ArkTS import lazy转为普通import后语法通过。
  3916677越过原失败方法，停在后续3917087的调用引用义务；其他拒绝见
  `actual-prefix-v1/manifest.json`。实验输出不替代全量零回退及实际方法语义验收。
- 生产CLI SHA256 `bfe2543c264c12f36a7e7eb37716c4b5b042f0612efb61b560dca9d7f2ecf704`；
  实验CLI `fce954ee1fe3cf58a6a016d6bd7ca0c06b852d4992b54b056e64a58d504fc5d2`。
  初次归档因ENOSPC失败；清理本任务10个可重建诊断二进制/对象共216,363,328字节
  后重建成功，清理路径/哈希记录在`diagnostic-cleanup.json`。日志、输入和已验收
  输出保留。未运行暂停的全语料/RSS任务。

## 共享后续区域：源码树及流对应接入（2026-11-13，Codex）

- 接续 `e67b8f5f`。FunctionTree将RegionControl生成标签块，将RegionTransfer
  生成为原边或普通终止块所有的break；EmitBlock/Arm继续在退出前承担原边赋值。
  RegionOrigin/BlockExitOrigin与循环来源分开。TreeFlow独立核对块、目标、来源，
  并穿过包装节点核对函数体来源；标签分配复用真实语法祖先，括号规划保留区域。
- 新增解码源码测试：0/1/200/201次寄存器复制、基本块拆分、条件副作用和phi选择。
  16个源码变体、**1,152运行场景/16个删除break变异**通过；原生验证拒绝错误目标、
  来源及将phi赋值移至break之后的错误顺序。相关CTest **10/10，6.07秒**；
  CLI和测试构建通过。证据位于`build/review/codex-big-control-owner/`下的
  `tree-final-build.log`、`tree-final-test.log`、`tree-runtime.json`。
- **正式BuildControlPlan回退仍关闭，本次尚无已验收big.abc增量**。隔离实验链接版本
  检查9条同类记录，4827216和8403699生成完整源码；仅移除9/10个ArkTS
  `import lazy`修饰符后Node语法检查通过。其余分别停在循环投影、调用引用、
  源码结构或决策义务。此为实验导出，不是全量零回退或应用运行验收。
  证据：`actual-tree-v1/manifest.json`、`actual-tree-v1/syntax.json`。
- 8个独立O0样例越过控制和源码树校验后，仍因GuardedMember缺少可选调用投影
  被打印器拒绝。标签布局尚不能被现有可选调用恢复器合并；禁止移除拒绝检查、
  重读属性或改变this来获得输出。诊断`print-probe.log`定位至CallExpr打印。
- 当前生产CLI SHA256 `f39285f3d7b04b07914b2e62332ad1695368e8eefd7171d208b8e2759afcbba4`，
  实验CLI SHA256 `9b6bc3ec00e3f4ac18b2ed39a60b09ad4b2ea6163a6aa0d4c19f4795d93bc4cc`。
  未重跑全量big.abc/语料/RSS；正式基线仍为`9504fef9`的12,295完整记录。

## 共享后续区域：控制计划与独立验证（2026-11-13，Codex）

- 接续 `fbbd4ea3`，新增 `BuildForwardControl` / `VerifyForwardControl`。
  `RegionControl` 标识标签区域；`RegionTransfer` 区分原边出口与普通终止块出口。
  原节点和边保持唯一身份，return/throw不变成普通落空；构造、独立验证均为
  O(V+E)，使用现有ControlQuota。统一VerifyControlPlan入口识别该证明。
- **尚未启用BuildControlPlan回退，尚未接源码生成**。当前只接受正常单入口DAG，
  不接循环/异常投影。FunctionTree标签块、精确原边phi赋值和TreeFlow对应关系
  仍待实现；本次没有新增big.abc完整记录。
- 111图各覆盖return、普通及混合终止，64种确定性分支分配，
  **21,312次控制计划执行**逐节点/逐边对照原图；精确/不足预算、错误入口、
  出口目标/来源/后续及原边所有权变异均通过。原有Node布局执行对照继续通过。
- 新组件、8项现有控制测试及CLI构建通过；针对性CTest **10/10，10.71秒**。
  证据：`build/review/codex-big-control-owner/control-final-build.log`、
  `control-final-test.log`、`control-regression-build.log`。
  当前CLI SHA256 `6875ecf23dfee436b44e00235178f4ad1dcb97a45ff99a93d1896e4f39f89556`。
  未重跑big.abc/全语料/RSS，不能用此次组件测试替代端到端验收；
  已验收输出仍为`9504fef9`的12,295完整/1,624拒绝/55非执行记录。

## 共享后续区域：前向布局核心（2026-11-13，Codex）

- 接续 `9504fef9`。独立O0样例的共享节点只有跳转，但出边承担phi输入；
  big.abc同类节点还包含调用或返回，不能统一复制/绕过。新增
  `ForwardLayout`：单入口DAG拓扑顺序、标签区间、目标身份及开启索引。
  闭合顺序的区间合并使用单调栈，构造/独立验证均为O(V+E)，辅助空间O(V)。
- **仅布局核心完成，尚未接入反编译**。ControlPlan区域出口、原边phi传递、
  FunctionTree标签块/退出和TreeFlow对应关系仍待实现。没有新增恢复记录，
  不能将组件测试视为O0或big.abc端到端成功。
- 原生测试覆盖实际失败拓扑、节点重编号、100个生成DAG、200/201/400/800、
  构造器/验证器精确及不足预算，以及损坏覆盖/目标/开启链、环和额外入口。
  C++布局经Node执行，对照原始逐节点/逐边解释器，**111图 / 56,832场景 /
  111变异**通过；两项CTest **2/2（0.78秒）**。最大测试嵌套17。
  800组独立区域由朴素入口嵌套的解析栈失败改为深度1；不是任意深图保证。
- 新组件和CLI构建通过。重新链接CLI的SHA256仍为
  `07661dd1cd3872b8f30fc65f36d0e92de3385a231d57906c9adb2659611aae96`，
  与接受的 `9504fef9` 完全相同。完整记录仍 **12,295**、拒绝 **1,624**。
  未重复整包测试、未恢复暂停的广域corpus/RSS。
- 设计、参考实现来源/许可证、复杂度、限制及必需集成步骤见
  [forward-regions.md](forward-regions.md)。诊断与实验位于
  `build/review/codex-big-control-owner/`；最终组件日志为
  `layout-build4.log`、`layout-test4.log`、`layout-runtime.log`。

## big.abc：可选操作后的公共值与赋值（2026-11-13，Codex）

- 接续 `f371c79b`。`callSync` 的三种 nullish 分支已保留公共赋值和非空
  分支的调用，但旧语法选择只能输出调用自身的结果。现在将可选操作与其
  正常完成后的公共读值/写入分别表示；抛异常时不执行后续读写。
  复用值引用等价、formation、receiver 和作用域证明，没有新增样例分派。
- 持久副作用摘要以常量时间保留末项与前缀，避免逐候选扫描增长的序列。
  外层可选条件不能改变后续值的执行域；不能合并为 postfix 的情形保留
  原条件语句。未放宽零参数调用、callee 身份或副作用位置要求。
- 独立 `optional_tail` 八种源码、四种编译配置共32 ABC：**24正例**通过，
  其中8个从拒绝恢复、16个保持通过；每个 **1,680场景 / 2变异**。
  另外8个O0配置在旧/新构建均发生相同上游ControlOwnershipError，单独保留
  明确失败与未来正确恢复的边界测试，**不计为恢复**。覆盖回调修改/观察
  局部变量、非函数、getter、零参数、常量、嵌套可选链和独立后续调用。
- 原生测试覆盖0/1/200/201/400/800前缀副作用、块拆分、精确/不足预算和
  几何工作量。最终构建通过；固定 **71/71（188.51秒）**；源码对照
  **102组 / 327正例ABC** 加12个边界ABC（**70.646秒**）通过。
- 最终big.abc **13,974条**：完整 **12,295**、拒绝 **1,624**、非执行55；
  相对 `f371c79b` **新增1、回退0**，恢复记录5111599内的callSync。
  原有12,294条中12,279条字节不变；15条变化已逐项检查，调用/成员清单
  不变，仅一条减少4个重复空字符串字面量。30处变更语句通过 **7,200场景**
  受控对照；实际callSync通过 **2,880场景**。这些不是全应用或Ark执行。
- 所有发布源码语法通过；导出/合并/语法 **339.7秒**；三个进程峰值RSS
  保守求和 **741,588,992字节**。未恢复暂停的广域corpus/RSS；五分钟
  整体迭代目标仍未达到。证据位于
  `build/review/codex-big-optional-tail/final-validation/`，含comparison、
  changed.diff、source-inventory-review、fragment-review和actual-runtime日志。
  CLI SHA256 `07661dd1cd3872b8f30fc65f36d0e92de3385a231d57906c9adb2659611aae96`；
  输入SHA256仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 总体门槛未完成。下一项可复现缺口是8个O0样例的控制流重复所有权，
  big.abc另有9条同类拒绝；不能仅根据错误类别认定根因相同。

## big.abc：静态初始化的语法与词法作用域（2026-11-13，Codex）

- 接续 `bec6768d`。原生字段定义现在作为类元素参与语法规划，不再被组合成
  循环初始化器或逗号表达式。静态普通语句按连续区间共享静态块，保留有声明
  的词法边界和内部块。替代原先按 symbol kind 全部拒绝局部变量的限制。
- 统一 binding 投影发布最终引用的语义语句区间；仅当 private 空声明的全部
  引用在同一目标静态块、且位于原激活之后时，才移动无 RHS 的声明。
  输出阶段按实际 storage identity 检查目标作用域。跨原生字段引用、逃逸单元、
  条件激活没有因此获准；跨字段局部值仍是表示缺口，四种配置均明确拒绝。
- 独立 `static_scope` 四种源码 × 四种编译配置，共 **16 ABC**，每个
  **432场景 / 2变异**；覆盖显式类名和 this、循环、嵌套遮蔽、继承 setter、
  字段描述符、值身份和异常顺序。另有4个跨字段边界ABC，测试允许未来实现
  正确恢复，但禁止发布无效引用。Node差分不是Ark或全应用执行。
- 最终构建通过；固定回归 **71/71（189.77秒）**，全部源码对照
  **101组 / 303 ABC** 加4个边界ABC（**66.528秒**）。四个实际类的静态
  初始化通过 **330场景** 的受控依赖验证，不代表完整方法或全应用验收。
- big.abc **13,974条**：完整 **12,294**、拒绝 **1,625**、非执行55；
  **新增4、回退0**：GetUps、UrlFixer、FeistelObfuscator、BuiltInStore。
  原有12,290条中12,279条字节不变；另外11条仅删除相邻static块边界，
  表达式顺序和调用/成员/常量清单不变。全部发布源码语法通过。
  导出/合并/语法 **337.2秒**；三个进程峰值RSS保守求和
  **738,590,720字节**。未恢复暂停的广域corpus/RSS，仍未达到五分钟目标。
- 最终证据：`build/review/codex-big-static-scope/final-validation/`，包含
  `comparison.json`、`static-block-review.json`、`source-inventory-review.json`、
  `actual-runtime.log`、`export.log`。固定/源码对照日志在上一级。
  CLI SHA256 `ce21bf1e5c70d8a1d0f6860aa273f1b68b80a3aa030e162e0052f3023ce3a716`；
  输入SHA256仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 总体门槛未完成；下一项已定位的普通打印缺口是callSync可选调用后的公共
  赋值 continuation。结构元数据和本次四类恢复不代替端到端接受。

## big.abc：异常对应关系的求值保留（2026-11-13，Codex）

- 接续 `6a4fcb8e`。迭代器关闭和异常转发的校验依赖实际读取位置，但
  dead-definition / inert-statement 清理可能删除该位置，导致后续投影拒绝。
  校验器现显式发布物理求值要求；统一 demand 分析保留该求值及到达定义，
  语句摘要按语义所有权传播至父语句和 residual。数值排除证明本身不构成
  保留要求；普通安全消除继续工作。未放宽 TDZ、身份、作用域或关闭目标检查，
  未新增样例名称、opcode 序列、寄存器或块形状分派。
- 独立 `exception_demand` 六种源码 × 四种编译配置，共 **24 ABC**：
  五种正常初始化变体的20个配置在旧构建全部拒绝；4个TDZ反例原已通过。
  最终全部通过，每个 **1,152场景 / 2变异**，覆盖捕获作用域、赋值、
  迭代器读取/关闭异常、抛出undefined、初始化前读取和完成后闭包读取。
  原生测试覆盖有/无物理要求、不同before/evaluation点、到达定义、父/entry
  所有权、200/201/400/800和精确/不足预算。Node差分不等于Ark执行。
- 最终构建通过；固定集 **68/68（185.84秒）**，含新增原生测试；编译差分
  **100组 / 287 ABC（64.814秒）**。四个实际方法的受控依赖验证共
  **1,760场景**：事件分发/通知移除的事件及异常顺序，菜单闭包身份和已有
  position反馈路径；不是全应用运行，也未覆盖远程RPC所有分支。
- 最终 big.abc **13,974条**：完整源码 **12,290**、拒绝 **1,629**、非执行55。
  相对 `6a4fcb8e` **新增4、回退0**：EventDispatcher、FeedbackManager、
  NotifyCenter、CdpPopMenuManager。原有 **12,286条完整源码字节均未变化**。
  所有发布源码语法通过；导出/合并/语法 **335.7秒**，三个进程峰值RSS
  保守求和 **732,200,960字节**。未恢复暂停的广域corpus/RSS；本轮耗时
  仍超过五分钟，不能宣称完成该性能目标。
- 首次候选过度保留普通数值排除证明，固定回归失败且9020条既有源码变化，
  已修正并重新完成上述全量验收。该候选的 `final-validation/` 仅为诊断证据；
  本轮接受的是 `build/review/codex-big-exception-demand/verified-validation/`。
  CLI SHA256 `4c7e2b8141ace5ef218372f2b87d07261f3dad251b4afa2ad8b244e3dac4ebab`；
  输入SHA256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 仍保留少量证明需要的惰性读取，这是缺少显式证明退休表示的实现限制，
  不是语言约束。没有宣称所有表达式改写均具备通用退休模型。剩余普通
  TreePrintError:0 包括4个静态初始化器和1个可选调用后公共尾部；其余拒绝
  也未完成。当前结构/签名/函数体集成门槛未整体完成，不恢复扩展corpus。

## big.abc：可选调用中的条件参数程序（2026-11-13，Codex）

- 接续 `635e955e`。独立复现 `o.m?.(v ?? new Error())`、字面量 fallback、
  返回结果和普通条件参数均在旧版 TreePrintError:0 拒绝。条件参数已恢复为
  语句程序，但原生 optional 调用没有消费该程序的打印槽。
- 保留表达式/块/条件的独立正常完成摘要；外层 nullish 域可消费原始条件
  程序，不把内层条件误当外层域。前置效果放入第一个实际参数，位于 callee
  形成和非空判断之后、原参数求值之前。保持 receiver、异常、参数顺序和
  closed binding 写入证明；零参数及 array-argument carrier 仍是表示缺口，
  不制造参数或 iterator。声明和提前退出仍是语义屏障。
- 投影链和原始语句效果共用有界所有权工作队列；保留条件表达式和内层
  投影，避免漏执行或重放已投影判断。复用已有正常完成表达式打印程序。
  无新增样例名称、opcode 序列、寄存器布局、块形状或 selection 数量条件。
- `optional_argument_programs` 六个 pinned 编译样例在旧构建全部拒绝。
  主文件四配置各 **18,144场景 / 3变异**；try 文件两配置各
  **2,016场景 / 3变异**。try 的两个无优化配置仍在上游
  CallPlanError:4 / CallReferenceError:1 拒绝，单独保留输入与证据，未声称修复。
  原生测试覆盖拆块、200/201/400/800、精确/不足预算、callee 写入、零实参
  和 throw 屏障。实际四个方法 **3,840场景**通过受控依赖差分；不是全应用验收。
- 最终构建通过；编译差分 **99组 / 263 ABC（63.697秒）**；固定集串行
  **67/67（181.53秒）**；原生专项 **2/2**，原生既有执行差分376场景保留。
  新增规模/预算/屏障断言通过。一次无关全目标构建被主动中断，随后只构建
  CLI、固定集依赖和专项，最终所用目标均完成；未恢复暂停的广域 corpus/RSS。
- 最终 big.abc **13,974条**：完整源码 **12,286**、拒绝 **1,633**、非执行55。
  相对 `635e955e` **新增14、回退0**，包括 ArgumentManager、TabViewModel、
  VideoPlayerVM、FollowNotifyManager、HomeLifecycleMgr、CommentTopVM 等。
  所有发布源码语法通过。6条已有完整源码变化的AST调用/构造/成员/函数/update/
  字符串清单一致；逐段检查并对对应方法做 **5,184场景**旧/新差分通过。
  最终冻结构建的四个新增方法受控差分 **3,840场景**再次通过。
- 三分片导出/合并/语法 **318.1秒**，进程峰值RSS保守合计
  **732,495,872字节**，低于1,000,000,000；完整开发迭代仍未达到五分钟。
  CLI SHA256 `d2984f833d1cc3214065b4a627a6a152bc1d31f0c646b2731bf0811d19b5b1d3`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  证据及冻结输出：`build/review/codex-big-print-refusals/final-validation/`；
  比较/清理保留变化源码，仅内容一致的重复文件做硬链接去重。剩余调用证明、
  类/静态初始化打印等缺口继续开放，不以这些局部修复替代端到端验收。

## big.abc：嵌套可选求值的表达式/语句组合（2026-11-13，Codex）

- 接续 `99bce396`。内层独立空值域保留自己的投影，外层把原有 optional
  member/call 结果送入其 base；同域父节点继续合并原始判断。私有结果赋值
  只有在所有读取都位于 continuation 内且无捕获时才消除，不扩大其执行路径。
  全语法所有权区间索引包含变长参数、语句根和 update；写入排序索引用于证明
  接收者在前置效果之间保持身份。没有增加样例名称、寄存器布局或层数条件。
- 非空分支的前置表达式保留在计算成员键中，先于原 key/getter/参数执行；
  getter/call receiver、异常身份及强制 postfix 链保持。value call 尚无等价的
  前置效果槽，仍作为表示缺口拒绝。缺少 nil 域最终写入也不能删除或变成无条件写入。
  普通语句和循环头共用同一已提交投影；规划临时索引销毁后按实际保留容量释放
  预算，保留峰值证据，没有提高资源上限。
- 新增 `optional_composition` 四种 pinned 编译配置，旧构建全部
  TreePrintError:0拒绝，新构建全部完整；各 **4,224场景 / 3变异**。
  原生表达式链200/201/400/800工作量 **71,171 / 71,524 / 141,981 / 283,581**；
  语句链 **117,843 / 118,442 / 234,939 / 472,197**；前置效果
  **26,341 / 26,458 / 51,793 / 102,693**。覆盖反向arena、拆块、捕获、外部读取、
  receiver改写、缺失写入及精确/不足预算。原生执行差分 **376场景 / 6变异**，
  包括计算键、getter、抛出身份和 guarded-call 循环；专项CTest **2/2**。
- 最终编译差分 **98组 / 257 ABC（48.491秒）**；最终固定集串行
  **67/67（149.32秒）**。中间曾有富文本worker无详情退出；单独复测
  **1/1（13.39秒）**及上述最终整组均通过，未改断言或测试超时，原因未确认。
  既有 optional_statement 的同域根、位置和规模断言全部保留并通过。
- 最终 big.abc **13,974条**：完整源码 **12,272**、拒绝 **1,647**、非执行55。
  相对上一提交 **新增15、回退0**。新增包括 WidgetRightRecommendVM、
  WidgetRightCollectVM、WidgetRightPlayletChaseVM、WidgetRightPraiseVM、
  WidgetRightShareVM、CardVideoPlayerV2Component、SelectedResolutionManager。
  全部发布源码语法通过；**832条已有完整源码变化**已做AST调用/构造器参数数、
  函数种类/参数数、成员、update、字符串清单核对。831条一致；余下1条仅多出
  两个 discarded 空字符串字面量，已核对没有额外调用、读取或转换。这是差异
  检查，不冒充所有记录的执行等价证明。
- 第一版差异检查发现实际 onPlayerStateChanged 循环头重复执行 deref；已修复
  为消费同一投影。实际方法 **576场景**与上一验收源码一致，同一harness能拒绝
  有重复调用的候选。最终 WidgetRightRecommendVM 实际 spm 回调
  **4,000场景 / 3变异**通过，验证可选callee、返回值空值、receiver、参数构造和
  异常身份；使用受控依赖，不是整个应用运行验收。
- 最终三分片导出/合并/语法 **309.7秒**，进程峰值RSS保守合计
  **720,568,320字节**。完整开发迭代仍未达到五分钟目标。
  CLI SHA-256 `bcdc647ef8043963203695bc290b3ab8e39ee9e49f16f2fb51372bb4c841e689`；
  输入SHA-256仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  正式证据根 `build/review/codex-big-optional-composition/verified-validation/`；
  `candidate/`、`final-validation/`仅保留中间调查，不能代替最终验收。
- big.abc目标仍未完成。剩余 CallPlanError:4首因277条；普通 TreePrintError:0
  尚有23条，下一步按真实方法定位剩余投影/打印缺口；广域corpus/RSS继续暂停。

## big.abc：成员参数中的构造森林（2026-11-13，Codex）

- 接续 `b69c6dc0`。一次成员调用的参数可能包含通过普通调用或构造器连接的
  多个字面量组，例如 `{params: new Map([[key, selected]])}`。原实现遇到第二个
  组即拒绝；现收集同一 eager consumer tree 内全部独立组，保留每组真实的
  唯一外部消费和所有字段归属，再由同一个区间证明逐一消费分配、字段与选择。
  不按构造器名称、opcode片段、固定选择数量或样例形状恢复。
- route-local ConstructionMembers 持有借用视图所需缓冲；持久计划不保存这些
  span。原始字段排序后合并，域内构造位图支持O(1)成员查询和计费清理。
  收集O(O+F log(O+1))，合并O(F log(F+1))，新增O(A+F)存储；原有所有权、
  副作用、异常顺序及索引DefineOwnProperty义务不变。
- 新增 `reference_construction_forest` 四种 pinned 编译配置；旧构建四种均
  CallPlanError:4拒绝，新构建全部完整，各 **1,728场景 / 3变异**。检查普通调用、
  构造器、多个兄弟组、可选base、receiver、抛出身份、构造期间callee/条件变化。
  原生单参数200/201/400/800组工作量 **2,593,201 / 2,605,879 / 5,214,436 /
  10,494,912**，并覆盖复制、寄存器偏移、拆块、外来副作用、缺失证明反例及
  规划精确/不足的字节与工作预算。
- 最终编译执行差分 **97组 / 253 ABC（55.893秒）**；固定回归 **67/67
  （78.04秒）**；专项原生 **2/2（3.35秒）**。
- 最终 big.abc **13,974条**：完整源码 **12,257**、拒绝 **1,662**、非执行55。
  相对上一提交 **新增3、回退0、已有完整源码字节变化0**；新增 Refresh、
  CardStrategySmallRefreshComponent 和 FoldTabItemVM，全部发布源码语法通过。
  最终 FoldTabItemVM 实际 `buildModel` 捕获回调 **3,744场景 / 3变异**通过，
  使用受控依赖；不是整个应用运行验收。
- 三分片导出/合并/语法 **315.0秒**，三进程峰值 RSS 保守合计
  **711,163,904字节**，低于1,000,000,000上限。仍未达到完整开发迭代五分钟目标。
  CLI SHA-256 `3037547e8cb23e3f1f4ca59f6be70d09df8b36f28c569b21c770bf277259ef12`；
  输入SHA-256仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  正式证据根 `build/review/codex-big-nested-construction/final-validation/`。
- CallPlanError:4首因288→277，但并非11条都完成：目标 WidgetRightRecommendVM
  的失败推进到 TreePrintError:0。独立 `o.get?.()?.m(1)` 在旧/新构建均打印拒绝，
  已证实是独立的嵌套可选调用投影组合缺口：内层guarded call缺少完整可选投影。
  原打印保护保留；下一步补共同投影组合，不能直接删除receiver/guard检查。
  big.abc整体目标仍未完成，广域corpus/RSS继续暂停。

## big.abc：普通表达式选择臂与投影逻辑消费者（2026-11-13，Codex）

- 接续 `69757402`。成员参数中保留值与普通 getter/调用/拼接 RHS 的选择，
  复用共同 operand forest 与 dominated-event census，不再额外要求 RHS
  必须是字面量分配。原生 phi 输入须覆盖整个臂的事件；控制、原始 phi 边、
  副作用/异常顺序仍独立验证。已初始化 guard 不重复计为事件，读取仍计入。
- ReferenceArguments 保留已经求解的 phi 根，O(1) 查询 phi 输入的真实归属，
  不因 O0 额外寄存器连接丢失成员参数或分阶段数组元素的所有权。
  新增 O(V) 保留空间，精确字节/工作预算及少一步拒绝均覆盖。
- 第一轮全量候选发现 EmbedWebViewComponent 回退：内层可选调用结果被外层
  投影逻辑测试并保留，却因 conditional 表示没有消费者证明。现复用真值
  投影的全部纯谓词和确切 keep 边；额外观察仍拒绝。源码验证同时核对内嵌
  子树身份与 consumer，已保存 phased 值继续走 SnapshotValue。过程中三种
  phased 测试回退亦已修复；暂存索引数组的存储/initializer 校验未放宽。
- `reference_expression_arms` 四种 pinned 编译配置，各 **32,257 场景、6个
  合法错误变异**：30,720 成员调用场景与1,537数组场景。覆盖 getter、receiver、
  coercion、抛出身份、callee替换、重复读取、setter顺序、构造身份和自有属性。
  原生测试包含复制、寄存器偏移、拆块、外来副作用、错误 keep 边、额外观察、
  200/201/400/800，以及 coverage/ancestry/规划的精确与不足预算。
- 最终编译执行差分 **96组 / 249 ABC（46.126秒）**；固定回归 **67/67
  （72.04秒）**；专项原生 **2/2（3.86秒）**。先前失败日志保留，未改为跳过。
- 最终完整 big.abc **13,974条**：完整源码 **12,254**、拒绝 **1,665**、
  非执行55。相对上一提交 **新增4、回退0**：CSTitleBar、CardContainerComponent、
  InteractContainerComponent、MYTinyMenuCustomDialog。已有完整源码变化478条，
  调用/成员/更新/字符串 AST 清单均一致；该清单不是整个应用语义等价证明。
  全部发布源码语法检查通过。
- 三分片导出/合并/语法 **315.3秒**，三进程峰值 RSS 保守合计
  **726,843,392字节**，低于1,000,000,000上限。仍未达到整个开发迭代五分钟目标。
  最终实际输出菜单 Text.create 表达式 **16,640场景 / 3变异**；WebView scripts
  数组赋值 **768场景**，均通过。范围仅为提取表达式，不是整个方法或应用验收。
- 当前/冻结 CLI SHA-256：
  `b96e2d641ecb028af5f42d057bfcc0899c6533049b8da99fcb66c5a96bb0036a`。
  输入 SHA-256 仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  正式证据根 `build/review/codex-big-expression-arms/verified-validation/`；
  `final-validation/` 为发生一条回退的失败候选，不是验收结果。重复输出仅在
  字节相同/文件同一性与输入hash验证后清理，变化源码和失败日志均保留。
- CallPlanError:4 首因仍288条。已确认下一候选 entity7389464 / method7389826
  WidgetRightRecommendVM（131字节方法）仍拒绝，待继续独立缩减并修复共同模型。
  big.abc 整体目标未完成，广域 corpus/RSS 继续暂停。

## big.abc：初始化单元与保留选择值的阶段参数恢复（2026-11-13，Codex）

- 接续 `d9f7a980`。phased phi 输入和选择分支复用已经验证的 cell 初始化证明，
  将不再可能抛出 TDZ 的 guard 作为透明锚点；单元读取的副作用和异常顺序仍保留。
  未初始化、Hole、外来副作用及捕获初始化未闭合的情况仍拒绝。
- 成员调用参数使用共同的 dominance/availability 证明区分先于 callee 计算的
  保留值；纯谓词没有 effect-prefix 索引时，惰性建立一次共享可用性证明。
  同时被谓词和保留 phi 边观察的选择值在首次测试处保存，后续读取复用该值。
  传输副本保留原有类型化投影，独立用途统计仍验证临时变量原因；原生逻辑
  keep 边核对同一个保存 LHS，不复制 AST 节点或重复执行表达式。
- 开发中两次全量候选各暴露一条旧记录回退，已分别缩减并修复：
  CommentSaveComponent 的早期参数被错误纳入较晚调用区间；UTTPKBiz 的
  内层逻辑结果同时用于外层谓词和保留分支。另修复旧逻辑链的保存 LHS 验证，
  以及完整计划 census 前缺失保存值映射的边界读取。失败日志均保留。
- 新增 `phased_initialized_arguments` 四种 pinned 编译配置，各 **3,968场景、
  4个合法错误变异**；检查 receiver、getter/读取顺序、参数身份、catch 可见状态、
  async 拒绝/thenable、循环中的构造与保存值复用。原生测试覆盖真实 phased
  导入图、复制、拆块、200/201/400/800、初始化/Hole/guard 反例和预算边界。
- 最终编译执行差分 **95组 / 245 ABC（63.128秒）**，专项原生 **5/5（4.21秒）**。
  语义候选固定回归 **67/67（80.55秒）**；最终边界保护版固定回归首次
  **66/67（82.23秒）**，definition_elision_source_test 的10ms VM超时观察不同；
  隔离复跑该项及前置测试 **2/2通过（17.47秒）**，没有隐藏首次失败或修改测试。
- 最终完整 big.abc **13,974条**：完整源码 **12,250**、拒绝 **1,669**、非执行55。
  相对 `d9f7a980` **新增12、回退0**；包含 APTripLaunchCommonService、
  CommonInputViewModel、CommentTopComponent、TabLauncherModel 等。
  已有完整源码变化252条，调用/成员/更新/字符串 AST 清单均一致；该清单是
  补充检查，不是执行顺序或整个应用语义等价的证明。所有发布源码语法通过。
- 最终三分片导出/合并/语法 **310.4秒**，三个进程峰值 RSS 保守合计
  **715,440,128字节**。与边界保护前双分片候选逐条比较：13,974条状态/诊断
  及12,250份完整源码均一致。双分片为454.8秒、517,718,016字节；不能以此
  宣称完整构建/测试开发迭代已低于五分钟。
- 最终实际输出的方法执行检查：getUserPageCache **2,880场景**；saveReply
  setup/request dispatch **1,440场景**（回调保持pending）；_onTPKConfArrive
  对比原已验收输出 **2,432场景**。均使用受控依赖，非整个应用运行验收。
  激活早于声明的反例仍为 CaptureCellError:3 > CaptureError:1 > ScopeError:3。
- 最终当前/冻结 CLI SHA-256：
  `fe3339dcab77430ebb762ddaee6132be347a15ead2513d76a28932d9d7194a12`。
  输入 SHA-256 仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  正式证据根：`build/review/codex-big-initialized-arguments/bounded-validation/`；
  测试与失败过程日志在其父目录。`verified-validation/` 为此前语义候选，
  `final-validation/` 和 `accepted-validation/` 均为曾发生回退的未验收实验。
- 剩余 CallPlanError:4 首因290条。下一处 entity14790864 / method14791700
  已缩减为成员参数中嵌套 `||` 的普通 getter/拼接 RHS；现有恢复额外要求
  字面量构造，需要共同表达式事件归属证明替换该限制，不能扩展形状白名单。
  big.abc 整体目标仍未完成，广域 corpus/RSS 继续暂停。

## big.abc：字段归属查询索引化（2026-11-13，Codex）

- 接续 `b45aff0b`，消除下述 ReferenceObject 逐字段扫描风险。复用按
  OpId 升序填充的 CSR owner 范围，改为二分成员查询；该部分从
  O(owners + fields × owners) 改为 O(owners + fields log(owners+1))，
  无额外分配，每次比较计入工作预算。恢复条件和语义检查没有放宽。
- 原生测试新增200/201/400/800字段，包含复制、寄存器偏移、拆块，
  独立验证路由；精确工作预算通过、少一步拒绝，外来副作用仍拒绝合并。
  四个规模的完整规划工作量为5,427,318 / 5,454,116 / 10,943,537 /
  22,079,994；不是孤立查询计时，也不宣称整个算法只具有该复杂度。
- 固定回归 **67/67（85.34秒）**；编译执行差分 **94组/241 ABC（61.118秒）**。
  完整 big.abc **13,974条**：完整 **12,238**、拒绝 **1,681**、非执行55。
  相对 `b45aff0b` 新增0、回退0、已有完整源码字节变化0，所有输出语法通过。
  导出/合并/语法 **442.4秒**，两进程峰值 RSS 保守合计 **516,718,592字节**。
  不以单次运行宣称整包提速；输入身份未变。
- 当前/冻结 CLI SHA-256：
  `aec6cc21fbc170b0144cea851958df63aa9468157c2103cb78f26fc259bddae4`。
  正式证据根：`build/review/codex-big-reference-index/final-validation/`。
- 下一处已缩减为捕获初始化 const 的 `try { await o.m(flag ? a : b) }`。
  entity11097629 / method11098305 的正式输出仍为 CallReference 拒绝。
  原因是 phased phi 输入尚未消费已验证 cell guard 的投影；局部实验可让
  独立样本和真实记录通过，但未并入生产，仍需异常/初始化反例、规模及
  全量验证，不能算作新增完成。实验和日志位于同一证据根的父目录。
  big.abc 整体目标未完成，广域 corpus/RSS 仍暂停。

## big.abc：成员调用参数中的字面量字段归属（2026-11-13，Codex）

- 接续 `0d113fb2`，定位 Axios entity3909044 / method3909193。
  最小复现为 `o.request(merge(config || {}, {method, url,
  data: (config || {}).data}))`，原定向导出稳定拒绝于 CallReference。
- 字段 RHS 已被 SelectionIndex 归属于对象，但 ReferenceRouteIndex
  丢失了初始 EffectSnapshot 的父边，使第二个条件区域脱离外层调用。
  现在复用已有字段归属，新增检查为每操作 O(1)、无额外分配；唯一用途、
  接收者、快照约束和完整 Domain 副作用区间验证均保留，未新增局部形状规则。
- 新增 reference_literal_arguments 四种 pinned 编译配置，覆盖直接调用
  与捕获闭包；各 **1,728场景、2个合法错误变异**，检查 early getter、原接收者、
  参数期间修改成员、配置 getter、合并调用及异常身份；原型 getter 验证两次
  fallback 对象分配身份不同。最终样本定向全部通过。
- 固定回归 **67/67（83.21秒）**；编译执行差分 **94组/241 ABC（52.699秒）**。
  Axios 定向记录已完整恢复；从实际输出 AST 提取的目标闭包也通过同一组
  **1,728场景**。该执行检查只覆盖目标闭包，不等同整个 Axios 应用运行验收。
- 完整 big.abc **13,974条**：完整 **12,238**、拒绝 **1,681**、非执行55。
  相对 `0d113fb2` **新增完整6、回退0、已有完整源码字节变化0**；新增包括
  Axios、GroupMemberSettingPage、LongPressSpmView、SettingMetaDataComponent、
  O2oIntlPaymentDetails、BkCertGuidePage。所有发布源码语法通过。
  导出/合并/语法 **441.0秒**，两进程峰值 RSS 保守合计 **517,750,784字节**。
- 最终当前/冻结 CLI SHA-256 一致：
  `676140c79007154859ff5d8265cbba1433c0fb4e34f0403c7add6de9031f71bd`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  剩余首因中 CallPlanError:4 仍有304条；整体目标未完成，广域 corpus/RSS 暂停。
- 具体性能风险：ReferenceObject 既有逐字段 std::find 所有者查询为
  O(fields × owners)，大字段集合须改为索引并验证200/201及几何规模。
  本次只新增常量归属查询，没有增加该扫描；该风险已由上方后续修复消除。
- 证据根：`build/review/codex-big-reference-literal/`，包含 red/debug/green、
  四配置执行结果、Axios 实际输出与执行检查，以及完整导出和比较。

## big.abc：异常阶段的标量后缀参数恢复（2026-11-13，Codex）

- 接续 `1c67ed3f`。phased 候选使用公共 EffectOrder 的成功可用性；
  ToNumeric 与 inc/dec 的两个原始事件共同归属于一次原生后缀表达式。
  独立输入遍历和 canonical use 计数不再把已证明的内部配对当成外部用途。
  原始事件、异常端口和 catch 快照验证均保留。
- 新增 VerifyNumericUpdateRecovery：按原始私有 scratch 身份建立索引，
  对新 phased 候选在联合求解后，用一次包含可执行异常/cleanup 边的公共
  dominance 分析，检查实际 SymbolExpr 新值读取必须位于成功写回之后。
  原 normal 候选保留独立检查的原始调度顺序证明；NumericReadOrder 明确
  记录两种证明来源，避免用保守支配关系替换已有的相关分支证明。原生更新自身的捕获读取不混入新值读取。
  无逐变量图遍历；移动读取到转换前、异常绕过写回均拒绝，覆盖
  200/201/400 读取和少一步工作预算。
- 三个 profile、增减两方向、实际复制与寄存器重命名，normal/phased
  共24个后缀输出正例。最终原生/执行定向 **2/2（2.26秒）**，执行 harness
  **8,058场景、6个合法语法变异**。固定回归 **67/67（86.72秒）**。
- 新增四组固定编译配置的 phased_postfix_updates，覆盖 direct、indexed、
  async，分别通过 **11,934场景**（接收者、getter、索引、转换、异常身份与
  时序）。整体编译执行差分 **93组/237 ABC（66.241秒）**。
- 同一 catch 需要区分转换失败时旧 i 和后续调用失败时新 i 的四个原
  unresolved 样本仍按完全相同的类型化原因拒绝。SameCatch/快照等价门禁
  未放宽；异构内部快照检查点仍是实现缺口，不能解释成语言限制。
  captured-cell phased 合并也仍需独立证明。
- 最终 big.abc **13,974条**：完整 **12,232**、拒绝 **1,687**、非执行55；
  相对 `1c67ed3f` 新增完整0、回退0。两条完整源码合并了后缀更新，逐项
  审阅并对实际前后输出执行 **325场景**（含 TextEncoder 独立参考、回调/
  getter/store 异常、遍历中修改集合），均通过。所有发布源码语法通过。
  导出/合并/语法 **475.2秒**，两进程峰值 RSS 保守合计 **521,240,576字节**。
- 首轮曾发现 normal 相关分支证明被新支配检查误拒绝（entity6096796）；
  已以类型化证明来源区分旧调度与新 phased 义务，修复后重新跑全量。
  Axios entity3909044 的首个失败由 method3909387/call469 前移至
  method3909193/call31/property1，记录仍拒绝。独立方法/草稿导出缺少捕获
  上下文，不能据此声称原方法已通过完整验收。
- 最终 CLI 与冻结导出 SHA-256 一致：
  `e1615c9192ab6a0109d6c22069f4cd878f5f6d64d3f51bd2b5c6b31577f77d2a`；
  输入 SHA-256 仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  整体目标尚未完成，广域 corpus/RSS 继续暂停。
- 证据根：`build/review/codex-big-numeric-staging/`，包含固定/定向/编译
  回归、四个 unresolved 不变核验；`accepted-validation/` 保存最终冻结 CLI、
  输入身份、完整导出、语法/峰值与前后比较。`final-validation/` 是保留的
  首轮回退证据，不作为已接受结果。

## big.abc：后缀别名查询修复与原始双阶段对应（2026-11-13，Codex）

- 接续 `79698170`。真实复制输入暴露反向查询缺陷：公共配对证明接受
  alias 后的 inc/dec，但 PostfixUpdateOf 只扫描 ToNumeric 的直接用途，
  无法返回同一配对。测试先读取复制后的寄存器，稳定复现 red 断言。
  现在用两个 O(I) 双向表与独立 inverse/原始事件验证，查询均 O(1)。
  同时将候选 census 改为保守的 conversion/update/call 类型检查，
  实际配对仍由公共 alias、可用性和必达顺序证明决定。
- OperandCheck 保留 OriginalNumericUpdate；源流将原始 ToNumeric 对应
  到转换完成，将原始 inc/dec 对应到私有 scratch 写回之后。两个边界
  不可互借，替换/移除原生更新时一并撤销，不回退使用 whole-action。
  重复操作归属、错误更新方向、错误/缺失/越界反向索引均有拒绝测试。
  未修改保守 ISA 异常表，也未放开 phased postfix 发射条件。
- 原生正例验证三个 profile、增减两方向、寄存器重命名和实际复制输入；
  normal/phased 配对关系继续覆盖拆块、200/201/400 与精确/少一预算。
  新增12个实际解码/打印的 `f(i++); return i` 变体执行差分；完整 harness
  **6,978场景、6个合法语法变异**，覆盖 Number/BigInt、转换回调及调用异常。
  `f(old,new)` 加对象字段发布仍走原有 PredicateSnapshot 方案，未把它
  冒充已合并 postfix 的正例；原旧值/新值执行检查保留。
- 最终原生/源码定向 **2/2（2.13秒）**；固定回归 **67/67（75.30秒）**；
  编译差分 **92组/233 ABC（54.616秒）**。当前四个 unresolved phased
  ABC 的拒绝证据与 pinned manifest 完全一致，尚无异常阶段恢复增量。
- 尚须将配对作为两个原始事件的一次源表达式执行接入 phased 调度，证明
  新值结果/异常保存、数值算术不抛语言异常的当前 provenance。现有正常
  路径消费者限制与异常阶段门禁没有被直接删除。广域 corpus/RSS 继续暂停，
  整体 big.abc 与结构/字段/签名/函数体集成目标仍未完成。
- 最终 big.abc **13,974条**：完整 **12,232**、拒绝 **1,687**、非执行55。
  相对上一版新增完整0、回退0、完整源码字节变化0；所有发布源码语法通过。
  导出/合并/语法检查 **426.9秒**，两进程峰值 RSS 保守合计
  **492,535,808字节**，低于1,000,000,000。
- 最终冻结和当前 CLI SHA-256 一致：
  `04270a7b0ad6ae701ab9449a86a9bf0ff03ae839f7c0095f50dacc9098635793`；
  big.abc SHA-256 仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  证据根 `build/review/codex-big-numeric-correspondence/`：red、alias-green、
  native-final、fixed-final、compiled-final、still-unresolved；final-validation
  保存最终导出、比较、输入/CLI身份、语法/峰值和重复产物清理核验。


## big.abc：原生数值更新的转换/算术/写回端口（2026-11-13，Codex）

- 接续 `3dd775ab`。`RecoveryFlow::numeric_updates` 现在为每个原生
  UpdateExpr 保留捕获读取、ToNumeric 成功完成、Number/BigInt 算术和
  成功写回的独立边界。整个表达式的既有 action 接口不变；转换异常直接
  退出，不经过算术或定义。算术无语言异常依赖既有 source resource
  contract，没有改变保守的原始 ISA 异常表。
- 每个更新增加一个控制事件/边及一个 typed 端口记录，时间/空间 O(N)，
  公共预算和 retained capacity 统计包含新缓冲区；重建会清除旧端口。
  没有增加同块、PC、寄存器或样本形状准入。转换仍使用先前捕获的值，
  不在回调后重新读取绑定。
- 原生 numeric_update_tree 检查转换成功/异常分支、算术/写回顺序、原有
  整体 action、捕获值和异常上下文。既有 normal/phased、三种 profile、
  复制/重命名/拆块、200/201/400、old/new 差分及篡改检查继续通过。
  recovery_flow 的原直接转换→写回断言已更新为转换→算术→写回；追加
  重建删除更新时不残留端口检查，精确/少一预算检查仍通过。
- 最终固定回归 **67/67（76.87秒）**，编译差分回归
  **92组/233 ABC（55.015秒）**。首次固定回归仅旧直接边断言失败，修正后
  已完整重跑；没有把首次失败隐藏为通过。最终构建为 build/regression。
- 本项是 phased postfix 原始事件映射的基础，不是完整恢复增量。
  原始两个结果、异常快照及 phased 参数所有权尚未接入；不得直接放开
  flow 限制或将原生端口当作原始字节码对应证明。广域 corpus/RSS 继续暂停。
- 最终 big.abc 导出 **13,974条**：完整 **12,232**、拒绝 **1,687**、
  非执行55。相对上一版新增完整0、回退0、完整源码字节变化0；所有发布
  源码语法通过。导出/合并/语法检查 **435.7秒**，两进程峰值 RSS 保守
  合计 **494,190,592字节**，低于1,000,000,000。四个固定 unresolved
  ABC 的完整拒绝证据与 pinned manifest 完全一致，未冒称通过。
- 最终冻结和当前 CLI SHA-256 均为
  `237aab4a788cd6a37a57b7ef380a001f1e49613f86363831864113f77ce4b636`；
  big.abc SHA-256 仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  证据根 `build/review/codex-big-numeric-ports/` 保存最终 build、fixed、
  compiled、still-unresolved；final-validation 保存冻结 CLI、导出清单、
  comparison、identities、big-final-summary 及去重核验。整体目标、实例
  字段/完整签名/函数体集成门禁仍未完成。


## big.abc：后缀转换/更新配对改用公共事件证明（2026-11-13，Codex）

- 接续 `4e5416ae`。已实现 `numeric_update.cc`：通过 typed def-use/alias 身份
  找到 ToNumeric 与 inc/dec，以共用 EffectOrder、必需执行锚点、成功可用性
  和双向必达事件方程证明配对。普通 postfix 路径改读 O(1) 索引，替换过去
  同块/局部扫描配对。独立验证重新核对每条提供关系；没有按 PC/opcode布局
  新增分支，也没有把更新的异常事件抹掉。
- 这只是配对证明：旧值用途、新值可用性、源表达式归属、异常快照和原始
  Commit/throw 仍是各自的独立义务。原生测试验证同一分析可用于 phased IR，
  但引擎尚未将 phased postfix 发射接入；四个固定 unresolved ABC 仍拒绝。
  不把原生关系通过算作异常阶段调用恢复或完整覆盖增量。
- 新表和锚点 O(I)；复用 EffectOrder 的
  O((B+E)log B + U log U + I+V) 公共索引，所有容量/工作计预算。
  无逐更新 CFG 遍历或局部范围扫描，无 postfix proposal 时不分配表。
  200/201/400 普通关系工作量 **4,120 / 4,139 / 7,920**，phased 为
  **31,840 / 31,988 / 61,440**；三种已支持 profile 的结果一致。
- numeric_update_tree 覆盖复制、寄存器重命名、拆块、old/new 值、异常路径，
  新增 debugger 插入拒绝、错误/越界来源及伪造跨事件配对拒绝，精确/少一
  bytes/work。既有节点、源流、执行差分和方向变异检查保留。
- 编译回归 **92组/233 ABC（42.191秒）**，固定回归 **67/67（81.61秒）**
  均通过。广域 full-corpus/RSS 继续暂停；整体目标和实例字段/签名/函数体
  门禁仍未完成。下一步须把两个原始事件的多结果关系接入 phased 参数
  所有权与异常保存，不能直接放开 kPostfixUpdate 的 flow 限制。
- 最终 numeric_update_tree 原生/源码执行测试 **2/2（2.10秒）**；最后的
  伪造跨 debugger 关系反例在最终版本重跑通过。生产 CLI 未在最终导出后改动。
- 最终整包仍 **13,974** 条：完整 **12,232**、拒绝 **1,687**、非执行55；
  新增完整0、完整记录回退0、完整源码字节变化0。所有发布源码语法通过。
  导出、合并和语法检查 **454.8秒**，两个 CLI 峰值 RSS 保守合计
  **514,785,280字节**，小于1,000,000,000。
- 冻结与当前 CLI SHA-256 一致：
  `b50b5cdcfae6959a6f9e48629572569efb61e6ccf58eb0b38ce4c4373a5ce66c`；
  原始 big.abc 仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  证据根 `build/review/codex-big-phased-postfix/`：inspect、native-final、
  native-ctest-final、compiled、fixed-tests-final、still-unresolved；final-validation
  保存 big-final、comparison、identities、big-final-summary、failure-changes 和
  duplicate-cleanup。仅清理核验相同的重复输出/输入副本，原始输入未改。

## big.abc：定位异常阶段后缀参数的 Reference 阻塞（2026-11-13，Codex）

- 接续 `f0519c80`，本轮完成根因定位和固定反例，**尚未修改引擎或新增完整
  记录**。当前整包仍完整12,232、拒绝1,687、非执行55，目标继续进行中。
- 最新 manifest 中首个 CallPlanError:4 拒绝有308条，其中298条为成员
  property 的 kCrossRegionValue、8条为 kEffectSnapshot、2条无 property。
  这些是首个失败分类，不能推断308条都是相同语义缺口。
- record3909044/method3909387：callee op450 保留为跨区域值，call op469
  有两个参数。其间 op453/461 是 ToNumeric、455/463 是 Increment、458/466
  是索引读取。旧数值同时供索引和更新使用，phased 调度保持这些多个用途
  的值为 root，Reference 校验因 property 未内联而拒绝。
- 现有 PostfixSource/CellPostfixAt 使用普通路径同块局部前提；proposal 和
  VerifyEvaluationPlan 均显式禁止 phased postfix。不能简单删除 flow 或
  same-block 检查：需要公共 def-use/event 模型证明旧值/新值身份、转换次数、
  成功写入、异常快照和参数/receiver 顺序，再接入 phase effect ownership。
- 固定 `postfix_update_arguments/unresolved/phased.js` 和四组 SDK/API12
  default/O0 ABC，当前引擎均稳定拒绝同一 Reference 原因；manifest 存在
  unresolved_probes，未计入92组/233 ABC通过集。三个独立源码函数涵盖
  direct、indexed 与 suspended；没有把该源码提供给引擎。
- 新差分 harness 自校验 **11,934** 用例，七种语法合法错误变体检出；覆盖
  Number/BigInt/string/Symbol、valueOf、getter、任意抛出值、catch 中的 i
  和 await。自比较仅验证 harness 能运行，**不是反编译通过证据**。
- 证据根 `build/review/codex-big-call-reference-next/`：trace、inspect2、
  pinned、oracle-self、oracle-mutations。当前 CLI SHA-256 仍为
  `ed5181e2e5f15cb4a5b11be00e3454e08d103628f15b1e9d6a496378221bdc9a`。
  无生产变化，因此未重跑整包；广域 full-corpus/RSS 仍暂停。未改原始ABC。

## big.abc：普通函数延迟声明使用公共生命周期证明（2026-11-13，Codex）

- 接续 `b918659a`。record14214432/method14215009 的 op52 在 draft1 首次
  写入 cell1，而原始 allocation op2 在 draft0。普通路径要求声明与分配位于
  同一生成块，这是表示限制；并非缺少写入或可以丢弃的绑定检查。
- 现在普通 BuildCellLifetimes 接受已有 deferred 表，由同一个 Planner 建立
  私有作用域证明；TreeFlow 独立调用并验证实际声明归属。所有访问和闭包
  demand 必须被声明作用域包围，声明须是原分配的后代，且不能增加循环
  激活（已有环境 renewal 证书例外）。原分配事件、TDZ 首次写入验证保留。
  未新增样本名/布局/opcode 分支，未放宽外部捕获、身份或动态实例约束。
- 独立 function/arrow/nested 源码四种 SDK/API12 default/O0 旧 CLI 全拒绝、
  新 CLI 全完整；每配置 **24,000** 个差分通过。覆盖初始化前调用、初始化
  抛错后保留闭包、任意抛出值、getter/receiver 顺序和两次独立调用。
  七种语法合法错误变体检出；源码仅用作外部 oracle。
- 原生 cell_plan 新增普通路径窄作用域、外部捕获拒绝、循环新实例拒绝和
  精确/少一 bytes/work；200/201/400/800 的工作量为
  **42,658 / 42,871 / 85,258 / 170,458**。沿用已有作用域区间和 demand
  索引，无按变量图遍历；新增分析和 retained 映射计预算。
- 最终核心 **3/3（0.24秒）**、固定回归 **67/67（83.52秒）**、编译回归
  **92组/233 ABC（49.372秒）**通过。目标 record14214432 已完整；外层
  提前创建闭包的 early-return 独立探针仍被 enclosure 检查拒绝，不冒充恢复。
  实例字段/完整签名/函数体门禁与整体 big.abc 目标仍未完成。
- 最终整包 **13,974** 条：完整 **12,232（+17）**、拒绝 **1,687**、非执行55。
  原有完整记录回退0，原有完整源码字节变化0。新增完整包括14214432，完整
  entity/源码路径集合见 comparison.json；所有发布源码语法通过。没有用语法
  检查替代设备执行等价或整体目标验收。
- 导出、合并和语法检查 **449.0秒**，两个 CLI 峰值 RSS 保守合计
  **525,467,648字节**，小于1,000,000,000。冻结/当前 CLI SHA-256 一致：
  `ed5181e2e5f15cb4a5b11be00e3454e08d103628f15b1e9d6a496378221bdc9a`。
  原始 big.abc 哈希仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-binding-next/`：trace/detail、single-probes、
  after-probes、target-after、fixture-comparison、mutations、native-scaling、
  native-final-tests、fixed-tests-final、compiled-final；final-validation 保存
  big-final、comparison、identities、big-final-summary、failure-changes 和
  duplicate-cleanup。只清理已核验相同的重复输出与已核验 hash 的输入副本；
  原始 ABC/sample.tar.gz 未改。广域 full-corpus/RSS 继续暂停，目标保持进行中。

## big.abc：选择表达式内的局部 catch 保存（2026-11-13，Codex）

- 接续 `2e86c11c`。record14214432/method14215096 在选中分支外提前发出
  singleton throw save，破坏 TreeFlow 分支位置。现在共享和局部保存均按
  实际 selected-expression 归属生成原生逗号前缀，原操作表达式 ID 不变。
  局部保存仍使用自己的 throw plan，未推广为共享组，也未放松位置检查。
- 独立父节点索引恢复前缀，核对 copy origin、精确顺序、私有槽和保存源；
  新鲜验证通过后才标记 embedded local bundle。原始 stage coverage 保留
  operation/edge/handler，源流仍验证可用性、到达定义与执行次数。普通语句
  保存保持原路径。早期“所有 singleton 统一分组”试验触发反例，已完全撤回。
- 工作量 O(N+E+P+L+S)，表达式、父索引和保存容量均计预算；无样本名、
  opcode 序列、寄存器布局、固定选择次数或按变量重复图遍历。原生局部测试
  覆盖复制/寄存器/拆块、反转/提升/错误保存、精确与少一预算；200/201/400/800
  draft 工作量约33.93/34.11/67.91/135.82百万步。生产预算未变。
- 新增 local_catch_snapshot 四种独立源码（optional/member/conditional/logical）
  及四组 SDK/API12 default/O0 ABC，旧 CLI 全拒绝、新 CLI 全完整。
  每配置 **165,888** 个差分通过；九种语法合法错误变体均检出。源码仅作为
  外部 oracle，未输入引擎。核心 **3/3（11.98秒）**，固定回归
  **67/67（82.34秒）**，编译回归 **91组/229 ABC（48.962秒）**均通过。
- record14214432 仍未完整：首个诊断推进到 method14215009 的绑定检查；
  不把诊断推进算作完整覆盖。实例字段/签名/函数体门禁与 big.abc 目标仍
  未完成。广域 full-corpus/RSS 保持暂停。
- 最终整包 **13,974** 条：完整 **12,215（+1）**、拒绝 **1,704**、非执行55。
  新完整 entity **3903686**，原有完整记录回退0，原有完整源码字节变化0。
  所有发布源码语法通过；未据此宣称设备运行等价或整体目标完成。
- 导出、合并和语法检查 **459.5秒**，两个 CLI 峰值 RSS 保守合计
  **507,150,336字节**，小于1,000,000,000。冻结/当前 CLI SHA-256 一致：
  `06cc51aa47da0531a4189c7798e1f2be57909e5faeb5661b7f2666569cdf1cfc`。
  原始 big.abc 哈希仍为
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-following-placement/`：fixture-comparison、
  mutations、final-core-tests、fixed-tests-final、compiled-tests-final；
  final-validation 保存 big-final、comparison、identities、big-final-summary、
  failure-changes 和逐字节/同 inode 确认的 duplicate-cleanup。输入副本删除前
  校验原始 hash；原始 ABC 与 sample.tar.gz 未改。目标继续进行中。

## big.abc：共享保存采用已认证的调用 Reference 归属（2026-11-13，Codex）

- 接续 `5b0b8bd9`。根因并非需要放宽到达定义检查：共享保存的 Owners 从
  pre-fusion inline forest 起步，却漏掉已认证的 phase_references 当前
  consumer 边，把同一原生调用拆成了相互覆盖的保存组。现在先加入这些
  typed use 归属再统一解析 forest，涵盖 callee、较早参数和嵌套调用祖先。
  未包裹 callee、未改变 AST 接收者、未修改快照验证或增加样本/布局分支。
- 快照一致性、源值可用性、支配、handler、独立到达定义和执行次数仍必须
  通过。新增遍历 O(R)，R 不超过操作数，逐项计工作，无新增 retained 存储；
  consumer 范围和表大小校验保留。实例字段/签名/函数体门禁未因此宣告完成。
- 真实 record **9288461** 已完整且语法通过；固定的 unresolved-call 原始 ABC
  从拒绝变完整。新增 call_catch_snapshot 五种源码，四种 SDK/API12 default/O0
  配置旧 CLI 均拒绝、新 CLI 均完整；每配置 **21,600** 个差分用例通过。
  覆盖 ||/&& 参数、较早参数副作用、嵌套调用、算术组合、await/thenable、
  getter/coercion、receiver、任意抛出值与 catch 可见快照。
- 八种语法合法错误变体全部检出：receiver 丢失、参数调序、多余 fallback、
  错误 logical、提前参数读取、错误快照、遗漏 await、重复 callee。
  原生 phase_composition/phased_decision_prefix **2/2（7.50 秒）**通过，
  包括原有 200/201/400/800 和错误 snapshot/slot/entry/coverage/order 检查。
- 最终固定回归 **67/67（85.31 秒）**，编译回归 **90 组/225 ABC（54.077 秒）**
  通过。之前的较早固定/编译日志不代替最终验收；全部相关测试目标及 CLI
  已针对最终生产库重新链接。广域 full-corpus/RSS 继续暂停。
- 最终整包 **13,974** 条：完整 **12,214（+4）**、拒绝 **1,705**、非执行 **55**。
  新完整 entity 为 5288674、9288461、11312171、14849099，完整记录回退 **0**。
  两份已有完整源码变化（8891484、14360470）逐字节核对：仅分别删去6/2条
  紧邻相同私有快照赋值，保留前一次成功读取，期间无求值/回调，其余源码
  字节完全相同。所有发布源码语法通过；未以语法通过代替运行时语义验证。
- 导出、合并和语法检查 **448.2 秒**，两个 CLI 峰值 RSS 保守合计
  **507,969,536 字节**。冻结与当前 CLI SHA-256 一致：
  `a68b9b866c0b92dc62c91759e5efb93baabc03e15c5a09e53aef7d67f7d484ce`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  另有8228984、14214432的拒绝诊断进入后续检查，仍未完整，不计为覆盖增量。
- 证据根 `build/review/codex-big-call-stage-owners/`：pinned-after、target-after、
  fixture-comparison、mutations、native、fixed-tests-final、compiled-tests-final；
  final-validation 保存 big-final、comparison、source-changes.diff、text-review、
  failure-changes、big-final-summary、identities 和 duplicate-cleanup。仅清理
  同 inode 或逐字节核验相同的重复输出，输入副本哈希确认后移除，原始 ABC
  和 sample.tar.gz 未改。**big.abc 目标仍未完成，保持进行中。**

## big.abc：定位成员 callee 与选择参数之间的 catch 保存冲突（2026-11-13，Codex）

- 接续 `0ef9d0fe`，本轮是下一处实际阻塞的定位和独立复现，**没有新增引擎
  修复或完整记录**。当前 CLI SHA-256 仍为
  `f22758fcdd49ddaec5874bb6fba83bb3470cf17a0e0ff5fd6d16e158b0fdfa0c`。
- record **9288461**、method **9289285** 的 TreePrintError:0 来自
  PrepareClassNames → PrepareSourceVariables → PlanBindingInitializers →
  CurrentProjection → VerifyExceptionStageRecovery。实际首次失败在到达定义
  核验，非打印 token：point780/binding26 预期 definition47，实际为48。
- draft stmt58/59 分别是保存 expr288/290，stmt60 才是调用结果赋值 expr313。
  两个保存均读取私有 symbol14，原始 ValueId120 相同，但 entry 分别为
  op274 和279。root164 是 member callee，root172 是调用；调用参数为
  logical-or expr171，含原生保存前缀。后一个参数入口保存先于 callee 求值
  发出，遮蔽前一个快照；不能直接删除 reaching-definition 核验来接受它。
- 新的固定 `selection_catch_snapshot/unresolved-call.js` / default ABC
  以 `o.target.m(o.arg || '')` 独立复现同一检查失败：point112/binding9
  预期 definition12、实际13。编译器、源码、ABC hash 和命令已写入 manifest
  的 unresolved_probes；它不是通过夹具，未增加 89 组/221 ABC 的通过计数。
  scratch 的成员 &&、成员 || 非空 RHS 同样拒绝；普通嵌套调用/成员读取通过。
  flag 条件参数在更早 census 阶段拒绝，不能混称为同一个根因。
- 下一步需将共享保存的原始 entry、当前求值入口与 callee/参数的 reference
  语义统一建模，或提供公共的动态快照等价证明。直接给整个 callee 加逗号
  会失去 receiver，给整个 call 加前缀会提前参数保存；相同原始 ValueId
  也不能独立证明循环动态实例、生命周期、可用性和异常时可见值相同。
- 证据根 `build/review/codex-big-selected-print/`：trace-all、reaching-actual、
  original、tree-values、argument、entry、probes、member-probes、pinned-before、
  pinned-debug、identities。单文件 O0 调试对象链接当前库；最终 CLI、原始
  big.abc 未修改。最近整包仍为完整12,210、拒绝1,709、非执行55；无引擎
  变化故未重跑整包/固定回归，广域 full-corpus/RSS 继续暂停。目标保持进行中。

## big.abc：在选择表达式内部保留共享 catch 保存（2026-11-13，Codex）

- 接续 `82060a92`。生成器用带去重的公共表达式归属遍历标记 selected operands，
  将认证共享保存放到实际子表达式入口的原生逗号前缀；只重写父表达式边，
  保留原操作表达式 ID，取消对应的外层重复语句。普通 local-stage 不冒充共享组。
  新鲜 TreeEdgeFlow 独立索引实际父节点，核对 copy origin、精确槽顺序、私有
  binding 和返回值身份；原始输入、handler、到达值、支配及执行次数证明仍执行。
- 统一预留全部共享槽的逗号容量，包括没有 control decision 的逻辑选择，避免
  与后续 symbol/decision 节点抢用容量。构建和验证为 O(N+E+L+S)，所有容量和
  retained 值映射计入预算；未新增样本、寄存器、opcode 序列或固定布局分支。
- 实际目标 record **8891484** 已完整。新增四种 SDK/API12 default/O0 夹具
  旧 CLI 全拒绝、新 CLI 全完整，各 **414,720** 个差分通过；嵌套 &&/||、
  算术组合、可选调用及后续 observer、await/thenable、getter/coercion、任意
  抛出值、receiver 与 catch 可见值均覆盖。九种语法合法错误变体检出。
- 原生嵌套夹具包含复制、寄存器选择、拆块、双槽保存，拒绝反转逗号、移出
  惰性 RHS 和错误保存来源；精确/少一 bytes/work 验证保留。200/201/400/800
  的 draft 工作量约 35.51/35.71/71.08/142.18 百万步。800 组在原 128 MiB
  测试预算下正确资源拒绝，再以独立 256 MiB 测试预算验证缩放；生产预算未改。
  旧生成器与当前检查链接运行新嵌套回归会失败（exit -6），不是仅检查新输出。
- 最终固定回归 **67/67（179.90 秒）**，编译回归 **89 组、221 个 ABC
  （36.398 秒）**通过。核心 3/3 通过。早期整包预检在容量复查前运行，不能
  当作最终二进制验收；最终导出另存于 `accepted-validation`。
- 最终双分片首轮 shard0 在 entity12332277 以 ExportError::kOutput（8）退出，
  当时磁盘仅剩约 438 MiB；失败日志保留。对预检输出逐字节核验后去重、删除
  同 inode 的分片链接及哈希一致的输入副本，释放空间。保留已成功 shard1，
  仅重跑 shard0；不把首轮失败或预检耗时算作最终通过证据。
- 最终 **13,974** 条：完整 **12,210（+6）**、拒绝 **1,709**、非执行 **55**。
  新完整 entity 为 8286011、8891484、9037444、9813522、10535578、14360470；
  完整记录回退 **0**、已有完整源码变化 **0**，全部发布源码语法检查通过。
  两个成功 CLI 峰值 RSS 保守合计 **501,121,024 字节**；补跑 shard0、合并及
  语法检查共 **417.5 秒**，此值不含此前 shard1 和失败尝试，不能作完整冷跑耗时。
- 冻结和当前 CLI SHA-256 均为
  `f22758fcdd49ddaec5874bb6fba83bb3470cf17a0e0ff5fd6d16e158b0fdfa0c`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  拒绝诊断变化另外核对：9288461 进入 TreePrintError:0，13137462 从
  TreeFlowError:4 进入 :5，6232240 保持 FamilyEnclosureError:3 内存拒绝但
  首个报告方法改变；三者均未计为完整，不能宣称对应缺口已解决。
- 证据根 `build/review/codex-big-selection-stages/`：fixture-comparison、mutations、
  native-before、native-accepted、fixed-tests-final、compiled-tests-accepted；
  `accepted-validation/` 保存最终 big-final、comparison、failure-changes、
  big-final-summary、identities、失败日志及 resume-export。预检保留在
  `final-validation/`，与最终二进制验收明确分开。重复输出仅在 inode 或
  逐字节相同核验后清理，输入副本须哈希一致；原始 ABC 和 sample.tar.gz 未改。
- **big.abc 目标仍未完成**。剩余调用计划、结构/初始化、completion、表达式
  归属与打印等拒绝继续保留 typed 证据；实例字段、全局变量、完整签名及
  函数体端到端门禁仍需持续验收。广域 full-corpus/RSS 继续暂停。

## big.abc：定位逻辑选择内 catch 保存的错误语句位置（2026-11-13，Codex）

- 接续 `bde5119b`，本轮为实际 big.abc 定位，**尚无引擎修复或覆盖增量**。
  当前 CLI 与上次冻结 SHA-256 相同。record **8891484** 的实际失败方法
  **8892070**、op118/pc341 在 TreeFlow 的 branch-placement 检查拒绝：
  原始操作映射到 stmt70，但当前块游标遇到 stmt69。stmt70 是逻辑选择的
  ExpressionStmt（expr452），不是普通 IfStmt；不能将检查改成跳过前置语句。
- stmt69 是 expr492 的私有保存 AssignmentExpr，origin712 对应异常 edge283。
  该原始分支属于 logical region2，邻近共享组9 为 root127/entry119/handler1200。
  生成器 `EmitBranch` 遍历 selection_paths，调用普通 `EmitBlock`；后者会把
  条件 arm 内的 throw_assignments 追加到外层 draft。需要保留保存的惰性
  求值范围，而非放宽独立语句归属证明。当前已证实额外保存位置；尚未完成
  任意嵌套/组合表达式的保存表示和独立消费验证。
- 固定 nested 编译探针复现同一机制：op19 应映射 stmt24（IfStmt），游标
  却遇到 stmt22/expr47；其 origin69 是异常 edge62，源为 op27 的右侧
  ValueNamedRead。共享组 root28/entry27，保存不应提前放到外层条件之前。
  新 scratch 探针 OR、AND、mixed 仍拒绝，ternary 完整；错误阶段有所不同。
  这些结果不是允许按布尔表达式形状添加分支的依据，也不计入通过夹具数。
- 后续修复应给共享保存建立公共的原生表达式入口表示，保持原操作/值身份，
  由独立消费者核对逗号前缀、真实 selected arm、handler、到达值及执行次数。
  不能把嵌套选择的保存无条件并到整个 decision 的前缀，也不能忽略多余语句。
  本轮未修改恢复检查，未重跑没有代码变化的整包/固定回归；上一轮完整
  **12,204**、拒绝 **1,715** 仍为最近整包结果，不声称本轮重新验收。
- 证据根 `build/review/codex-big-branch-owners/`：target-debug、target-statements、
  target-origin、nested-debug、statements、origin、edge、shape-probes、identities；
  O0 单文件调试构建链接当前库，原始 ABC、`sample.tar.gz` 未修改。广域
  full-corpus/RSS 继续暂停；big.abc 目标保持进行中。

## big.abc：共同初始化求解后的 catch 保存次数证明（2026-11-13，Codex）

- 接续 `c3f0e7e0`。当前 CLI 复现双 await 夹具在 point167 的次数检查失败：
  第一保存到第二保存之间的私有读取仍有 bootstrap TDZ 边。公共初始化求解
  尚未执行，不能据此声称有真实异常，也不能直接删除该边。
- 保守图上的原始身份、私有槽、保存来源、支配、精确到达定义和 handler 检查
  保持执行；返回当前图的 typed stage-boundary 义务并计入 retained bytes。
  `PrepareRecoveryProjection` 在共同初始化/值/异常联合求解与边精化后，必须
  通过双向 universal boundary histories 才可返回。事件身份不变，异常/挂起
  边只由现有共同求解器处理，没有增加 opcode、布局、样本或槽数分支。
- 新原生测试覆盖 2/200/201/400/800 个保存、透明事件、整组重执行、表达式
  单独重放、跳过保存、真实 throw、无限循环，以及精确/少一 bytes/work。
  `phase_composition_test` 通过。双 await 的四种 SDK/API12 default/O0 配置
  旧 CLI 均拒绝、新 CLI 均完整，每配置 **18,432** 个差分通过，七种语法合法
  错误变体检出。全部编译回归 **88 组、217 个 ABC（31.924 秒）**通过。
  最终固定回归 **67/67（176.75 秒）**通过。
- **整包完整数未增加**：13,974 条仍为完整 **12,204**、拒绝 **1,715**、
  非执行 **55**；新增/回退/完整源码变化均为 0，拒绝诊断亦无变化，全部语法
  通过。不能把双 await 编译夹具通过称为 big.abc 已完成或覆盖数增加。
- 最终导出、合并及语法检查 **433.3 秒**，两个 CLI 峰值 RSS 保守合计
  **500,940,800 字节**。冻结与当前 CLI SHA-256 一致：
  `b25663b8202c1888ec0b5dab8f6d6577aaf6f92e4a9a614e15bb2d241da83028`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-stage-counts/`：debug、graph、fixture-comparison、
  mutations、native、fixed-tests、compiled-tests、remaining-probes；final-validation
  的 big-final、comparison、failure-changes、big-final-summary、identities 和
  duplicate-cleanup。只清理同 inode 或逐字节核验相同的重复输出，输入副本在
  hash 核验后删除；原始 ABC 与 `sample.tar.gz` 未修改。下一步应直接沿 big.abc
  仍拒绝记录定位实际首个失败，不把这个已修复夹具继续当作整包主阻塞。
- 嵌套混合条件、early-effect 和 observed-postfix 探针仍拒绝。字段/全局/
  签名/函数体 gate 仍开放，广域 full-corpus/RSS 保持暂停；big.abc 尚未完成。

## big.abc：Number 恒等转换与 catch 保存存活（2026-11-13，Codex）

- 接续 `3dbb1820`。普通异常出口复用 `FlowExcludedNumberFailure`：只有公共
  Number 身份证明成立才允许没有物理转换 action；输入值及 completion 来源仍由
  联合求解器传递至 handler。共享保存验证按 operation 建立有预算的索引，验证
  原始异常边和 catch 目标，不以 action 缺失本身作为免检条件。
- 死存储清理保留不可变共享覆盖证据仍引用的私有保存及其外层语句。普通无用
  写仍可消除；当前会保留冗余私有赋值，后续优化须同时退役对应覆盖证据。
  新增索引和标记为线性空间/工作量；没有添加样本、指令序列或布局分支。
- 整包 13,974 条：完整 **12,204（+1）**、拒绝 **1,715**、非执行 **55**，
  无回退，所有已发布源码语法通过。新增记录 **3902805**（DeviceInfoCapture）。
  四份原有完整源码共七处变化仅将同位置成员读取存入新临时变量，并重复相同的
  私有 catch 保存后执行 typeof；逐项规范化还原与旧源码完全一致。
- 最终导出、合并及语法检查 **431.9 秒**；两 CLI 峰值 RSS 保守合计
  **500,432,896 字节**。当前与冻结 CLI SHA-256 相同：
  `cadab78c7622de77f6f7cf3c6c5b1697894b9cfd7bcc40b3062742234158efc0`。
  输入 SHA-256 仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-number-stages/`：final-validation 的 big-final、
  comparison、text-review、failure-changes、big-final-summary、identities；
  fixture-comparison、mutations、core-tests、fixed-tests、compiled-tests、
  baseline-native、remaining-probes。已核验相同字节/同 inode 的重复产物才去重，
  原始 ABC 和 `sample.tar.gz` 未修改。
- 原生回归覆盖 200/201/400/800、逆序定义、同语句普通死写、无效保存和精确/
  少一预算；用旧实现链接新测试会失败，新实现通过。核心 3/3 通过；固定回归
  **67/67（174.51 秒）**，编译回归 **87 组、213 个 ABC（30.837 秒）**通过。
- 新 SDK/API12 default/O0 四配置旧 CLI 全拒绝、新 CLI 全完整，每配置
  **23,040** 个运行差分通过，七种语法合法错误变体检出。覆盖 await/thenable、
  任意抛出值、getter/callback 次序、receiver、循环转换、副作用及 catch 可见值。
  一个手工 Number/catch 原型未生成预期共享保存，未纳入测试或通过证据；
  端到端证据来自已固定的编译夹具，外部源码只作为差分 oracle。
- 双 await 保存、嵌套混合条件、early-effect 及 observed-postfix 调用探针仍拒绝。
  字段/全局/签名/函数体 gate 仍开放，广域 full-corpus/RSS 保持暂停。
  **big.abc 尚未完成**；单条完整状态不代表位置映射或应用设备运行已验收。

## big.abc：短路条件右侧的共享 catch 保存（2026-11-13，Codex）

- 接续 `83a347bd`。有公共表达式入口证明的共享 catch 保存可在短路 RHS 中
  输出为原生逗号前缀。独立 TreeEdgeFlow 在该惰性域内按组消费原始边、槽及
  操作数身份，记录保存定义和覆盖关系；普通局部保存仍需独立入口证明。
  每个保存赋值均计入前缀数组和表达式容量预算，支持一个入口的多个槽。
- **整包完整数未增加**：13,974 条仍为完整 **12,203**、拒绝 **1,716**、
  非执行 **55**；新增 0、回退 0，原有完整源码文本全部相同，全部语法通过。
  五条拒绝记录（3902805、8228984、8891484、9288461、13137462）推进到后续
  义务；不能把组件通过算作整包完成。
- SDK/API12 default/O0 四配置旧 CLI 均拒绝，新 CLI 均完整，每配置
  **46,080** 个差分通过：&&/|| 短路、falsy/nullish/Symbol/object、原始值与
  thenable await、resolve/reject、getter/callback 次序、任意异常、receiver 和
  catch 可见值。七个语法合法变异全部检出。编译回归 **86 组、209 个 ABC**
  （31.426 秒）通过；最终固定回归 **67/67**（181.88 秒）通过。
- 原生新测试验证 fresh TreeFlow 的复制、寄存器变化、拆块、双槽保存与
  200/201/400/800 规模，并拒绝交换逗号顺序或移出惰性 RHS 的树；单槽/双槽
  精确与少一预算通过。共享保存规模的 draft 工作量约 18.43/18.53/36.85/
  73.76 百万步。原生完整目标通过。该手工证明夹具的变量准备仍有独立缺口，
  原生测试不声称完成其源码输出；编译夹具提供端到端输出证据。
- 已固定两个不计入通过数的编译探针：嵌套混合条件在 fresh TreeFlow 分支
  statement 归属处失败；双 await catch 值在保存/表达式逐次配对检查处失败。
  普通 local-stage 探针亦未恢复。未放宽上述检查或引入形状分支。
- 原目标记录 3902805 已越过 method3903441/pc201 的 RHS 保存。外层打印诊断
  标记 source_method3902967；O0 单文件调试确认实际失败仍在内层 **3903441**：
  original op154（expression100、stage root103、edge371、handler709）含
  **OriginalNumberIdentity**，变量投影后的 original action 缺失，导致
  exception_stage_recovery.cc 的 action.has_value 义务失败。下一步需证明
  数值转换的消除及异常覆盖如何对应，不能直接跳过缺失端口。
- 最终导出、合并及语法检查 **444.2 秒**，两个 CLI 峰值 RSS 保守合计
  **523,190,272 字节**。冻结 CLI SHA-256
  `815d67fa418d603ed3d30d92e9aee6d9f4577b1552abaf292501fc647d6e7ff9`；
  输入仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
  一次早期试验导出因容量复查主动终止，未作为验收；最终结果来自重建后快照。
- 证据根 `build/review/codex-big-decision-stages/`：final-validation 的 big-final、
  comparison、failure-changes、big-final-summary、identities；fixture-comparison、
  mutations、native-accepted、fixed-tests-final、compiled-tests-accepted；
  remaining-gaps、target-stage-details、nested-debug、multiple-debug。仅对已验证
  相同的输出去重，原始 ABC 和 `sample.tar.gz` 未修改。广域 full-corpus/RSS
  继续暂停，字段/全局/签名/函数体 gate 仍开放；**big.abc 尚未完成**。

## big.abc：await 根节点与 catch 到达定义（2026-11-13，Codex）

- 接续 `623cbb30`。统一 catch 保存允许原生挂起节点作为表达式根；保留
  resume/throw/return 边界，不允许把带保存的挂起点融合到后续 consumer。
  保存来源、handler、可用性、支配及逐次执行证明全部保留。变量恢复通过
  公共稀疏数据流查询每个异常入口的实际到达定义，替代“一条语句最多一次
  保存写入”的布局限制；证明查询不产生可观察读取或增加死代码需求。
- 最终整包 **13,974 条：完整 12,203，拒绝 1,716，非执行 55**。新增记录
  **4078812 DownloadUtil**，回退 **0**；原有 12,202 份完整源码文本全部相同，
  全部输出语法通过。新增源码经静态检查，未声称完成整应用 Ark 运行验收。
- 新增 SDK/API12 default/O0 四配置旧 CLI 均拒绝、新 CLI 均完整；每配置
  **3,240** 个运行差分通过，覆盖原始值/thenable、resolve/reject、getter、
  回调效果、任意异常值、receiver、catch 保存和 0/1/2/200/201 次循环。
  六个语法合法的语义变异全部检出。生成器 callable envelope 仍为开放缺口，
  没有计入本次通过配置。
- 原生公共查询测试以有限状态 oracle 对照 **1,024** 个图/arena 变体，包含
  分支、回边、同点写入前观察、重复查询、需求隔离和 200/201/400/800、预算
  边界。三个原生专项通过。全部目标重建后固定回归 **67/67**（171.67 秒）；
  编译回归 **85 组、205 个 ABC**（28.622 秒）通过。第一次并行重建/测试出现
  stale-producer 失败及构建别名错误，已修正并串行重跑；不采用初次结果。
- 本轮无优化调试确认原目标 3902805／3903441 的旧失败实际在 root await
  op21，而非 module read op15。现推进到短路 RHS op64／pc201 的 catch
  staging，仍拒绝；尚需证明保存赋值在条件右侧的惰性执行位置。查询的生命期
  检查仍保守拒绝存在 unavailable 事实的保存 cell，尚无分区生命期查询。
- 导出、合并和语法检查 **433.7 秒**，两个 CLI 峰值 RSS 保守合计
  **503,070,720 字节**。冻结 CLI SHA-256
  `61fc1dcf764789da657094d63f0b2a4bc2f8a93d5f7b1669209482913ca22393`；
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-stage-availability/`：final-validation 的
  big-final、comparison、failure-changes、big-final-summary、identities；
  fixture-comparison、mutations、fixed-build-final、fixed-tests-final、
  compiled-tests-final；debug、boundary、projection-debug 定位日志。
  仅清理已逐一校验的分片重复输出和输入副本，对相同输出硬链接去重。
  原始 ABC 和 `sample.tar.gz` 未修改。字段/全局/签名/函数体 gate 仍开放，
  广域 full-corpus/RSS 仍暂停；**big.abc 尚未完成**。

## big.abc：纯内联操作的 catch 保存边界（2026-11-13，Codex）

- 接续 `55b07640`。统一 catch 保存区间不再被已内联纯操作的旧 SSA 定义位置
  提前锚定。仅排除既有 inline 证明下的 eager、无效果、无控制且 direct/pure
  source 语义的操作；效果、控制、保留快照和协议边界仍参与入口/支配证明。
  handler、快照相等、保存值可用性、异常覆盖及独立重建检查全部保留。
- **整包完整数没有增加**：13,974 条仍为完整 **12,202**、拒绝 **1,717**、
  非执行 **55**。回退 0，原有完整源码文本全部相同，全部语法通过。此为
  通用语义缺口修复，不能替代 big.abc 端到端完成。记录 14849099 仍拒绝，
  失败从打印阶段变为方法 14849468 的 TreeCensus 义务；未输出未验证源码。
- 原生新增 early-pure 测试用旧实现链接运行失败，用新实现通过，覆盖三个
  ISA profile、200/201/400/800 规模、精确/少一预算及伪造保存入口拒绝。
  SDK/API12 default/O0 四配置旧 CLI 均拒绝，新 CLI 均完整，各 **36,864** 个
  运行差分通过（getter/call/coercion 次序、receiver、catch 可见值、分支和
  任意值异常）。六种语义变异全部检出且语法合法。
- 最终构建、原生专项、固定回归 **67/67**（109.20 秒）、编译回归 **84 组、
  201 个 ABC**（30.125 秒）通过。提前 getter 的对照固定为 unresolved probe，
  不计入成功配置；独立异步探针也仍拒绝。
- 最初目标记录 3902805／方法 3903441 的检查调用仍未恢复：旧统一方案在
  catch 值可用性检查处选择纯 copy op1 为入口；本次排除该历史定义后，
  后续观测入口为 module read op15。其效果边界仍保留，优化调试信息不足以
  单凭此日志认定下一项精确义务。证据 remaining-gaps.md、uniform-failure、
  uniform-after 和 target-after。未绕过模块读取或异常状态检查。
- 整包导出、合并及语法检查 **433.3 秒**；两个 CLI 峰值 RSS 保守合计
  **506,855,424 字节**。CLI/冻结快照 SHA-256 均为
  `5037780c4099d4fd84335217f35a6883f5ef2eba8a6d209bb392444df0b7742c`；
  输入 SHA-256 仍为 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-checked-order/`：final-validation/big-final、
  comparison、failure-changes、big-final-summary、identities；final-fixtures、
  runtime-summary、mutations；baseline-native、native-final-tests、final-tests、
  compiled-tests 日志。旧验收目录仅对逐字节相同文件硬链接去重；原始 ABC 和
  `sample.tar.gz` 未修改。字段/全局/完整签名/函数体 gate 仍开放，广域
  full-corpus/RSS 继续暂停，**big.abc 尚未完成**。

## big.abc：选择值的成员引用观察（2026-11-13，Codex）

- 接续 `925399bf`。联合使用分析复用实际 callee/base/receiver 身份证明，将
  唯一成员基值与其显式 receiver 视为一次原生 Reference 求值，不再要求该
  选择值还必须被后续 predicate 测试。额外 base/receiver/keep 使用仍不借用
  此证明，选择真值、effect/exception 次序、调用区间和独立验证均保留。
  使用索引仅增加每个 SSA 值的常量存储，无名称、opcode 或固定布局补丁。
- 最终整包 **13,974 条：完整 12,202，拒绝 1,717，非执行 55；新增 10、回退 0，
  既有 12,192 份完整源码文本全部相同**。新增 APBGAudioExtension、
  EditDefAccountInfoVM、AuthCommunityViewModel、CommentJumpComponent、
  SocialStrangerSessionSettingViewModel、RechargePage、XMediaIDAutoOcr、
  ScanMainPage、ScanRoutePage、ScanRouter。完整输出全部语法通过；这不等于
  整个应用的 Ark 运行验收。
- 构建、原生联合使用专项通过；固定回归 **67/67**（110.71 秒）。原生新增
  复制、寄存器偏移、optional arm 拆块、receiver 不匹配拒绝，以及
  200/201/400/800 调用的工作量增长（约 5.04/5.06/10.15/20.43 百万步）。
- SDK/API12 default/O0 四配置均完整，各 **40,824** 个运行差分通过：可选链
  边界、`||`/`??`/条件选择后的成员调用、falsy/nullish、callee 捕获、getter
  次数、所有 receiver、参数顺序及任意值异常。七种语义变异全部检出。
  编译回归 **83 组、197 个 ABC** 通过；样例源码未输入引擎。
- 整包导出、合并、语法检查 **436.8 秒**；两个 CLI 峰值 RSS 保守合计
  **511,606,784 字节**。CLI/冻结快照 SHA-256 均为
  `c0d58130f0554be1bdb5bd377cb670e99ac7c14186cda69bd0c3d4e8af7b378d`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-call-observations/`：final-validation/big-final、
  comparison、big-final-summary、identities、gains-review、merge-verification；
  expanded-fixture、runtime-summary、mutations；regression-build、native-tests、
  final-tests、compiled-tests-accepted 日志。64,554 份分片文件与合并结果逐一
  验证 same-inode 后清理分片重复树和输入副本，原始 ABC 未修改。
- **big.abc 尚未完成**。紧邻 join 的跨块观察在原生缩减例中仍会遇到既有
  snapshot/ownership 缺口；这些拆块没有计入通过变体，也没有添加形状分支。
  前轮 O0 phi 首次读取/复制问题仍开放。字段、全局、完整签名、函数体的
  端到端 gate 未关闭；广域 full-corpus/RSS 仍暂停，`sample.tar.gz` 未修改。

## big.abc：条件选择的执行区间组合（2026-11-13，Codex）

- 接续 `280f4d31`。用已发布选择的实际 consumer、inline/prefix owner 和条件
  证明建立依赖关系，替代“必须是 saved selection”的限制。每个选择缓存起始
  cursor 和原始异常代表，按真实顺序交替消费归属事件与子选择区间；显式有界
  栈避免递归与重复祖先扫描。外部使用、独立提前参数、copy/edge、catch 和
  local-stage 检查保留，独立验证重新构建区间。未使用名称或 opcode/layout 补丁。
- 最终整包 **13,974 条：完整 12,192，拒绝 1,727，非执行 55；新增 6、回退 0，
  既有 12,186 份完整源码文本全部相同**。新增 CSTemplateComponentNext（3645249）、
  Bundle2HFMMicroApp（4991447）、ComponentWidget（4997628）、CNKAppRender
  （5082062）、config-service/service（5123442）、FortuneTabSearchTitleView
  （6157790）。全部 **12,192** 份完整输出语法通过，不等于整应用 Ark 执行验收。
- 最终构建通过；固定回归 **67/67**（109.49 秒），编译回归 **82 组、193 个
  ABC**（24.79 秒）通过。原生组合专项（2.47 秒）加入外层 addition、条件内
  混合选择及 1/200/201/400/800 copy/split 变体、工作量增长和独立证明拒绝。
- SDK/API12 默认两配置旧 CLI 均拒绝，新 CLI 均完整，各 **31,104** 个运行差分
  通过：callee/receiver、getter 次数、falsy/nullish、Symbol、可观察 ToPrimitive、
  任意值异常、catch 回调及独立提前选择。五种语义变异全部检出。对应 O0 ABC
  已固定为 unresolved_probes，仍拒绝，**没有计入通过配置**。
- 剩余明确缺口：O0 中内层值通过纯复制进入保留 phi，当前直接使用计数未形成
  内层选择证明；两个独立可选值参与条件计算时也只发布外层选择。当前组合器
  不接管未证明候选。证据 remaining-gaps.md、unsealed-uses/gate、siblings 日志。
  原始长链测试的接受假设不成立，保留为 unaccepted-predicate-chain-test.cc；
  未计作通过，也未据此放宽生产条件。
- 首轮整包采用较早的区间实现，结果同为新增 6、无回退，但不作为最终基线。
  最终重跑导出、合并及语法检查 **421.2 秒**，两个 CLI 峰值 RSS 保守合计
  **502,202,368 字节**。CLI/冻结快照 SHA-256 均为
  `9b5545f4115be93554f7285d244c589fd5cc4c12833dfaa20a52aeaee4d372a8`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-predicate-spans/`：final-validation/big-final、
  comparison、big-final-summary、identities、gains-review、merge-verification；
  fixture-final、runtime-summary、mutations、before-and-unresolved；final-build、
  final-tests、compiled-tests 日志。磁盘不足曾中断静态库重打包，清理旧未接受
  产物后重新构建通过。分片副本经 same-inode 验证后清理；较早轮次仅删除与
  最终产物逐字节相同的文件，manifest、差异和日志保留。
- **big.abc 尚未完成**。字段/全局/完整签名/函数体端到端 gate 仍开放；广域
  full-corpus/RSS 仍暂停。原始 ABC 与 `sample.tar.gz` 未修改。

## big.abc：嵌套参数选择的闭合作用域（2026-11-13，Codex）

- 接续 `c3e86cf0`。将前缀使用闭包检查推迟到整个嵌套选择组完成证明后，
  仅使用实际 PhaseSelectionOperand 的前缀、条件、分支和 arm producer 归属。
  Euler 区间和排序索引表达自身/后代执行域，替代逐祖先子树扫描；提前参数、
  外部使用、兄弟域和非本选择 phi 仍拒绝。catch、local-stage、effect/order
  义务保留，独立验证重新构建证明；没有名称、PC、寄存器或 opcode 模式分支。
- 最终整包 **13,974 条：完整 12,186，拒绝 1,733，非执行 55；新增 2、回退 0，
  既有 12,184 份完整源码文本全部相同**。新增 CardLiveDataUpdateVM（7293751）
  和 PaasREPO（10548920）。全部 **12,186** 份完整输出语法通过；不等于应用
  Ark 运行验收。
- 最终构建和固定回归 **67/67**（110.95 秒）通过，编译回归 **81 组、191 个
  ABC**（24.53 秒）通过。原生专项 2/2（3.96 秒），覆盖 1/200/201/402、反向
  arena、祖先/外部域、缺失父候选、循环、exact/少一预算和几何增长。
- SDK/API12 default/O0 四配置旧 CLI 全拒绝，新 CLI 全完整，各 **21,600** 个
  运行差分通过：函数、类、捕获 this 的闭包，callee 捕获、receiver、getter
  次数、参数顺序、nullish/falsy、任意值抛错及 catch 自身抛错。六种语义变异
  全部检出；最终输出与接受变异测试的版本逐字节相同。
- 首轮整包曾产生两条回退，未接受。原因是错误要求候选视图必须包含每个父区域；
  现在缺失父区域仅形成局部根，不推断跨缺口归属。PageEventExecutor 和
  ShowcaseEntryView 定向复验恢复，第二轮整包确认无回退。失败证据保留于
  attempt1-validation；没有把首轮结果作为正式基线。
- 最终导出、合并及语法检查 **426.2 秒**；两个 CLI 峰值 RSS 保守合计
  **500,432,896 字节**。CLI/验收快照 SHA-256 均为
  `837e56891443545544b44d0e546072ca4d1c947e528a2b6add954747dccc1c78`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-closed-scope/`：final-validation/big-final、
  comparison、big-final-summary、identities、gains-review、merge-verification；
  fixture-final/summary、fixtures/mutations、final-build、final-tests、
  final-compiled-tests 日志。64,506 个分片文件经 same-inode 验证后清理重复树和
  输入副本，完整输出、日志及 manifest 保留。
- **big.abc 尚未完成**。CSTemplateComponentNext（3645249）已越过原方法
  3645626 的 scope 失败，仍在方法 3646400、PC 647 的跨区域调用证明处拒绝；
  见 target/manifest.json、next-callee.md。字段/全局/完整签名/函数体端到端
  gate 仍开放；广域 full-corpus/RSS 仍暂停。原始 ABC 和 `sample.tar.gz` 未修改。

## big.abc：原生静态字段与静态语句组合（2026-11-13，Codex）

- 接续 `0a513a84`。在既有 class-inner scope、无局部绑定和 void tail 证明下，
  将已恢复 AST 的词法序列输出为有序原生字段与 static block。保留 own-property
  definition 与普通 assignment 的差别、this/self、异常和执行顺序。透明拆块及
  arena 顺序不影响布局；不使用样本名、PC/寄存器/opcode 模式。控制/handler/
  labelled completion 区域内字段仍需独立表示证明，未强行提升；旧的缺失
  class-inner proof 与工厂参数 capture 门禁也未撤销。
- 最终整包 **13,974 条：完整 12,184，拒绝 1,735，非执行 55；新增 13、回退 0，
  既有 12,171 份完整源码文本全部相同**。新增 BeeStateMachine、UIPluginUtils、
  BeeRecordStateMachine、两处 ExtensionUtils、EnvironmentUtils、CCDNInstance、
  EmbedAPImageService、SchemaRouter、SentryHelper、EmbedNodeFactory、EngineUtils、
  Target。全部 **12,184** 份完整源码语法通过；不等于整应用 Ark 执行验收。
- 构建通过，固定回归 **67/67**（110.65 秒）通过。编译回归 **80 组、187 个 ABC**
  （22.51 秒）通过。新增树测试首次因 if 的 consequent 没有按结构契约包成 block
  而失败；修正测试后，透明块/反向 arena 共 **16** 个 1/200/201/402 变体、条件
  区域拒绝、exact/少一预算及几何工作量通过（tree_structure_test 0.89 秒）。
- SDK/API12 default/O0 四配置原 CLI 全拒绝，候选全完整，各 **252** 个运行差分
  通过。覆盖继承 setter、属性描述符、删除/只读/freeze、部分初始化类泄漏、
  receiver/self 身份和任意值抛错；五种语义变异全部检出。
- 导出、合并及语法检查 **428.0 秒**；两个 CLI 峰值 RSS 保守合计
  **515,751,936 字节**。CLI/验收快照 SHA-256 均为
  `ab38c64b23470da43503db78aa154aefda4d39aeea992ddbe5bfdeac00d11362`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-static-composition/`：final-validation/big-final
  完整输出及 comparison、summary、identities、gains-review、merge-verification；
  fixture-before/fixture-final、focused、native-final-tests、regression-tests 日志。
  分片仅清理经 same-inode 验证的副本及输入副本；日志、manifest 保留。
- **big.abc 尚未完成**。剩余 1,735 条拒绝中，调用引用/跨区域暂存类别仍有
  317 条；已选 CSTemplateComponentNext（3645249，方法 3645626）为下一因果
  定位入口，证据 next-callee.json。字段/全局/完整签名/函数体端到端 gate 仍
  开放；广域 full-corpus/RSS 仍暂停。原始 ABC 和 `sample.tar.gz` 未修改。

## big.abc：本地 catch 与外围 finally 的异常路径（2026-11-13，Codex）

- 接续 `4f614170`。RecoveryFlow 区分 return/jump 的外围 cleanup 与 throw 到最近
  catch 之前真正经过的 cleanup；本地 catch 先执行，catch 自身抛错仍经过 finally。
  所有 action/reference/property/construction/enumeration 异常端口共享该映射。
  原异常阶段验证器未改动，catch 身份、保存值、支配、执行次数及不跨实际 cleanup
  的义务仍保留。没有样本名、寄存器/PC 布局或 opcode 序列分支。
- 最终整包 **13,974 条：完整 12,171，拒绝 1,748，非执行 55；新增 4、回退 0，
  既有 12,167 份完整源码文本全部相同**。新增 ToolUtil（4798931）及 antcloudrender、
  metadataservice、xic 的 CommonUtil（8284914、9689116、10574705）。全部
  **12,171** 份完整源码语法通过；不等于整应用 Ark 执行验收。
- 最终构建、固定回归 **67/67**（105.89 秒）通过；编译回归 **79 组、183 个 ABC**
  （22.87 秒）及 phase_composition_test（1.51 秒）通过。原始异常投影测试现在
  区分 catch 后执行 finally 与先经过内层 finally 再到外层 catch，后者仍撤销证明。
- SDK/API12 default/O0 四配置各 **2,184** 个运行差分通过：getter/参数/调用抛错、
  模块绑定在参数求值时改变、receiver、catch 观察未提交结果、finally 抛错覆盖
  不同 pending 异常。六种语义变异全部检出。提前 return 探索样例发现官方编译器
  在 default/O0 将 finally 调用放入 catchall 保护范围，与编译前 JS 不同；旧/新 CLI
  输出相同，该样例未计为源码 oracle 通过。保留官方汇编，未声称 Ark 运行验证。
- 导出、合并及语法检查 **419.2 秒**；两个 CLI 峰值 RSS 保守合计
  **504,315,904 字节**。CLI/验收快照 SHA-256 均为
  `e42410c3e7805884a93b8d5c7361fd8be87e12e1e3f58580d89a94377071322c`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-catch-routing/`：final-validation/big-final 完整
  输出、comparison、summary、identities、merge-verification；fixture-final 的四配置
  运行与变异日志；final-build、final-tests、final-compiled-tests 日志；
  early-return-source-mismatch 与 probes 的编译差异证据。分片只清理验证与合并
  产物同一 inode 的副本及输入副本，日志和 manifest 保留。
- **big.abc 尚未完成**。BeeStateMachine 的同一静态初始化函数混合 own-field
  definition 与普通语句，仍需通用的静态字段/块组合输出；不得把定义改为赋值。
  其余 1,748 条拒绝、异步 O0 callee-snapshot、字段/全局/签名/函数体端到端 gate
  仍开放。广域 full-corpus/RSS 仍暂停；输入 ABC 和 `sample.tar.gz` 未修改。

## big.abc：循环末尾可选调用与共同跳转（2026-11-13，Codex）

- 接续 `c9c41e07`。将原始语句正常执行后继与 typed continue/break 目标建成
  有界 DAG；沿 null/undefined/other 域解释效果、共同写入和完成。支配区间证明
  被替换的全部后继仅从候选入口进入；保留原成员 Reference、receiver、getter、
  参数及异常顺序，打印原跳转及 label/源码范围。不按两个相邻 if、固定条件数、
  寄存器、样本名或 opcode 序列识别。声明/绑定作用域出口和 handler/finalizer
  是明确表示边界。loop-header/update/readability 不再独立移动已拥有的片段。
- 最终整包 **13,974 条：完整 12,167，拒绝 1,752，非执行 55；新增 1、回退 0，
  既有 12,166 份完整源码文本全部相同**。新增 asr_recorder（4820505），其异步
  runReadDataTask 末尾 `_onDecibel?.(calculateDecibelsFromBuffer(...))` 保留共同
  continue。全部 **12,167** 份完整源码语法通过；这不等于整应用 Ark 执行验收。
- 构建通过；固定门禁原 **65/65** 通过（整次含新增测试耗时 108.37 秒）。
  新增两项首次因手工测试树局部名字遮蔽而在作用域校验中失败，修正测试后
  **2/2** 通过（1.31 秒），生产代码未因此改动。门禁现固定收录 **67** 项。
  编译回归 **78 组、179 个 ABC** 全通过（38.27 秒）。
- 新增同步 10 函数的 SDK/API12 default/O0 四配置，各 **22,220** 个运行差分；
  异步 10 函数的 SDK/API12 default 两配置，各 **22,790** 个差分通过。
  旧接受 CLI 拒绝全部六份，新 CLI 全部完整。覆盖 await then 读取、getter
  次数、receiver/参数身份、computed key、嵌套调用、提前 continue/break、
  outer-loop 转移、空值/falsy 及每事件任意值抛错。六种语义变异全部被断言检出。
- 树级 **32** 个变体、**53,760** 个运行差分；1/200/201/402 条件、透明拆块、
  嵌套/顺序分支、反向 arena、不同出口、额外效果、后续读取、外来入口、作用域
  出口、共同 break、跨层带标签 continue、原始源码范围、exact/少一预算均检查。
  402 条件 work 小于 201 的三倍；成本与维护边界见 algorithms.md。
- 导出、合并及语法检查 **438.7 秒**，两个 CLI 峰值 RSS 保守合计
  **517,095,424 字节**。CLI/验收快照 SHA-256 均为
  `81ce574829e1100acf8f75cdd7be05a203bdef2799a84fd7ada9be15c07f37e4`。
  输入仍为 114,709,204 字节，SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 证据根 `build/review/codex-big-guarded-loop/final-validation/`：完整 `big-final/`、
  comparison、summary、identities、fixtures、mutations、verification 与合并检查。
  仅清理验证为合并文件同一 inode 的分片副本及输入副本；保留日志和 manifest。
- **big.abc 尚未完成**。异步 O0 在更早的 callee-snapshot 证明阶段仍拒绝，原始
  证据保留于同级 `async-o0-pending/evidence.json`，未计作通过；ToolUtil 的
  class-name 准备、BeeStateMachine 的 static-block 字段及其余 1,752 条拒绝
  仍待恢复。字段/全局/完整签名/函数体端到端 gate 仍开放；广域 full-corpus/RSS
  仍暂停，没有修改原始 ABC 或 `sample.tar.gz`。

## big.abc：可选调用的共同结果写入（2026-11-13，Codex）

- 接续 `c979a2e6`。语句级 null/undefined/other 解释现在分别建模丢弃结果与
  向同一原始 SymbolTarget 写入结果；所有正常域必须恰好写入一次，空值域
  写入 undefined。继续消费原有成员 Reference、形成顺序和 postfix 证明，
  保留赋值身份、receiver、参数、异常顺序及后续强制访问，不重新读取成员。
  不同目标、缺失写入、属性目标、额外效果、后续引用读取和 abrupt completion
  保留原语句。没有样本名、opcode 序列、固定寄存器或块布局分支。
- 最终整包 **13,974 条，完整 12,166，拒绝 1,753，非执行 55；新增 4、回退 0，
  既有完整源码文本变化 139**。新增 WindowContent（4386236）、WebViewTabVM
  （7864089）、AccountAuthServiceUtil（8038330）、ScreenShotPopupWindow
  （8461487）。全部 **12,166** 份源码语法通过；139 份变化中的 275 处共同赋值
  收敛为可选成员/调用，其余为原分支内容的缩进变化，差异和逐记录摘要已保留。
- 首轮整包没有接受：新增源码位置断言发现调用范围包含左侧赋值目标。
  打印器现先输出目标，再开始 RHS 调用范围；保留原赋值完整范围。重新导出后
  全部 12,166 份源码哈希与首轮相同，最终位置文件来自修复后的二进制。
- 最终构建、固定回归 **65/65**（107.58 秒）通过；扩展位置/顺序/预算专项
  **2/2**（3.51 秒）通过。编译样例 **76 组、173 个 ABC**（22.179 秒）通过。
  新增 8 函数的 SDK/API12 default/O0 四配置，各 **5,874** 个差分通过；旧接受
  二进制拒绝全部四份。测试涵盖 getter/参数顺序、callee 替换、receiver/结果
  身份、空值/falsy、闭包、computed key 和每个事件的任意值抛错。七种语义变异
  均由 AssertionError 检出；补充了调用返回空值后强制访问的反例。
- 树级测试覆盖 **160** 组、**64,000** 个运行差分，以及 1/200/201/402 个谓词、
  反向 arena、形成引用、computed/chained/value 调用、缺失/不同目标/属性写入、
  非 undefined 回退、额外效果与调用后的引用访问、源码范围、精确及少一预算。
  两种观察沿同一子节点就绪顺序线性处理，未增加生产预算或新的依赖。
- 最终导出、合并及语法检查 **426.0 秒**；两个 CLI 峰值 RSS
  保守合计 **507,527,168 字节**，低于 1,000,000,000。
  最终 CLI 与验收快照 SHA-256 均为
  `ba4ea1bc7a997fbedb8aa715e30f07eb1e83b33b48b3128f6f3f2200ce6e7293`。
  输入仍为 114,709,204 字节、SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 接受证据根 `build/review/codex-big-print-context/final-validation/`，含完整
  `big-final/`、comparison、summary、identities、四配置前后比较、变异日志、
  源码差异与位置修复前后比较。分片输出/输入副本在验证合并后清理，保留分片
  manifest 和日志。首轮 `validation/` 仅保留差异记录、源码哈希和诊断证据。
- **big.abc 尚未完成**。asr_recorder 的 guarded call、ToolUtil 的 class-name
  准备和 BeeStateMachine 的 static-block 字段仍有独立表示缺口；其余 refused
  记录及字段/全局/签名/函数体端到端 gate 继续开放。广域 full-corpus/RSS 测试
  仍暂停，未改输入 ABC 或 `sample.tar.gz`，不把 Node 差分等同于整应用 Ark 验收。

## big.abc：局部联合选择与调用域组合（2026-11-13，Codex）

- 接续 `f300ca62`。原始 optional/nullish 联合 phi 现在可在实际局部求值域
  独立证明，再由外层构造和成员调用复用。非保存值保留定义支配与完整 keep
  phi 闭合义务；保存值保留原始 storage/predicate/guarded-use 身份。
  新增 `SelectionDependencies` 区分实际 Domain 发布和单纯 placement 标记；
  调用证书分别记录独占 prefix 与独立 prefix，校验器重建完整有序清单及覆盖。
- 求值顺序使用既有 continuation 的 DSU 分组和稀疏 Kahn 排序，把后续字段的
  prefix 依赖放在候选入口前，同时保留字段各自的证明顺序。普通字段不能合并
  为不可分组，期间的调用参数仍需独立区间。没有加入样本、名称、opcode 序列、
  固定寄存器或块布局匹配；算法/预算/表示缺口见 algorithms.md 和形状限制记录。
- 最终整包 **13,974 条，完整 12,162，拒绝 1,757，非执行 55；新增 4、回退 0，
  既有完整源码文本变化 18**。新增 NavigationBar（4167047）、ChatBackupHomePage
  （5326799）、HCDownGuideTips（6709952）、AppGlobalCardContainerComponent
  （10657276）。全部 **12,162** 份输出源码语法通过。18 份既有源码变化已检查，
  包括临时名调整、保留值赋值位置、等价临时拆分及已初始化绑定的冗余读取消除。
- 中间候选曾错误地局部发布不完整 keep phi，或把字面量字段合并成不可分
  排序组；这些结果没有接受。前者由 partialKeep 和完整 prefix 证明约束修复，
  后者由 `Number(a.x || "0") || 0` 数组字段组合缩减例修复。最终 MyFollowerComp、
  STEventTracker、XRiverWindowProxy、FBDocument 四处曾回退的记录均完整。
- 最终构建通过；固定回归 **65/65**（173.63 秒）、联合/构造/独立 prefix 专项
  **6/6**（9.38 秒）通过；编译样例 **75 组、169 个 ABC**（21.677 秒）通过。
  新增 11 个函数的四种 SDK/API12 default/O0 配置，各 **105,204** 个差分用例
  通过；既有构造样例四配置各 **66,948** 个通过。覆盖 getter 顺序/次数、异常、
  方法替换、receiver、对象身份、nullish/falsy、保存值、字段与调用参数组合。
  旧接受二进制拒绝四份新样例；九种语义变异均由明确 AssertionError 检出。
- 单元检查还覆盖复制、寄存器偏移、拆块、缺证/重复/伪造/冲突证书、prefix
  查询状态恢复、cycle 拒绝、exact/少一预算与存储释放。200/201/400/800 个联合
  构造的计划 work 为 **16162929/16243509/32598069/65746485**；普通构造覆盖
  与依赖索引保持此前线性规模证据。计数日志在 `picker-probes/sparse-construction.log`。
- 最终导出、合并及语法检查 **425.8 秒**；两个 CLI 峰值 RSS 保守合计
  **505,233,408 字节**。最终 CLI 与验收快照 SHA-256 相同：
  `55e89c6540c7c2df0ea79ca3aab8906ea9736007c22873e26ec9f2368c9b949f`。
  输入仍为 114,709,204 字节、SHA-256
  `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`。
- 接受证据根 `build/review/codex-big-local-joints/final-validation/`：`big-final/`、
  `accepted-comparison.json`、`big-final-summary.json`、`source-changes.diff`、
  `identities.json`、`fixed-tests.log`、`focused-tests.log`、`compiled-tests.log`、
  `fixture-runtime.json`、`fixture-before.json`、`mutations/results.json`。
  同级 `validation/` 是含 FBDocument 回退的未接受候选；该候选曾因磁盘满中断
  合并并续跑，不得混用其时间/RSS。临时重复分片已清理，原始 ABC 和接受基线保留。
- **big.abc 目标仍未完成**：尚有 1,757 条拒绝，primitive fallback 的一般
  重物化、异常/异步与其余调用引用等仍需证明。NavigationBar 的本项缺口已关闭，
  不能据此关闭全量门禁。整包迭代仍超过五分钟；未恢复暂停的全语料/RSS，
  Node oracle 与语法/内部证明不等于整应用 Ark 运行验收。

## big.abc：条件构造依赖闭合与发布（2026-11-13，Codex）

- 接续 `8ca313a9`。普通选择现在区分构造候选与已发布视图。原始控制/phi
  输入保留身份，构造臂按共同控制包含关系绑定证明依赖；动态使用森林通过
  Euler 区间与 Fenwick 点更新检查 native placements 就绪，不固定重跑次数，
  不按嵌套层数重扫函数。既有 Domain 继续独立检查执行次数、效果/异常顺序，
  最终 SelectionArmCoverage 从真实 placement 重建整臂事件覆盖。
- 已发布同 phi 的结构化子选择归属由 parent 森林重建，prefix_parent 只排序。
  控制摘要另外排除没有额外事件却可能发散的纯控制循环；未表示的控制与单
  原始出口仍是实现边界。没有加入样本名、opcode 序列或固定寄存器/块布局。
  算法成本、来源、预算与表示缺口见 algorithms.md 和 shape-restrictions-audit.md。
- 最终整包 **13,974 条，完整 12,158，拒绝 1,761，非执行 55；新增 4、回退 0，
  既有完整源码文本变化 0**。新增 NetworkError（4235801）、PermissionTips
  （4352556）、PopTips（4355838）、RecordTips（4361859），此前均在条件构造
  参数的成员引用处出现 CallPlanError:4。全部 **12,158** 份源码语法通过。
- 首轮探索曾有 4 新增、1 回退，未接受。NoteDetailVM.initCommentModel
  回退来自 ObjectRoute 扩展了字段路径，却未检查新加入构造臂的就绪状态；
  最终校验正确拒绝，错误映射却误报 memory_limit。现在扩展路径全量检查
  就绪，结构证明失败归类 ownership，只有真实预算失败归类资源/工作耗尽。
  最终 NoteDetailVM 源码与原接受版本逐字一致；缩减回归加入四种编译配置。
- 最终构建、固定回归 **65/65**（172.62 秒）、专项通过；编译样例 **74 组、
  165 个 ABC**（18.250 秒）通过。新四份 ABC 各 **66,528** 个运行差分用例
  通过，覆盖嵌套对象、getter/方法替换/receiver、抛错、nullish/falsy/NaN/-0、
  字段顺序、保留值及扩展路径回归。旧接受二进制拒绝四份新样例；首轮探索
  二进制在默认/API12 默认配置复现扩展路径回归，两个 O0 原已通过。
  truthy fallback、重复 getter、receiver、条件范围、字段换序、丢保留读取、
  延后 callee 七种变异均由明确 AssertionError 检出（exit 1）。
- 200/201/400/800 项的 coverage work 为 230330/231481/460530/920930，
  dependency work 为 498451/500951/999333/2003822；整个计划 work 为
  5788643/5817484/11625035/23348499。复制、寄存器偏移、拆块、外来效果、
  纯控制循环、撤证、exact/少一预算和存储释放通过。
- 导出、合并及语法检查 **425.6 秒**；两个 CLI 峰值 RSS 保守合计
  **506,331,136 字节**。最终 CLI 与验收快照 SHA-256 相同：
  `154ed82cd5d562f2935fb957df2e47c1ec8f3b0c4b5ee16d208939ffcb456090`。
  证据根 `build/review/codex-big-arm-candidates/final-validation/`：`big-final/`、
  `accepted-comparison.json`、`big-final-summary.json`、`identities.json`、
  `fixed-tests.log`、`focused.log`、`compiled-tests.log`、`fixture-runtime.json`、
  `fixture-before.json`、`mutations/results.json`。父目录的 `big-final/` 与
  `exploratory-comparison.json` 是未接受的首轮，不得混用。
- **目标仍未完成**：NavigationBar 的原始 optional/nullish 联合使用尚不能在
  内层构造域独立发布，当前 call-route 证书与构造就绪仍有循环依赖。普通
  nullish 的缩减例现已完整。另有被编译器提升、沿多个原 phi 输入使用的
  primitive fallback，仍须一般的常量投影/重物化证明，不能忽略 Root 事件。
  整包迭代仍超过五分钟；未恢复暂停的全语料/RSS，未宣称整应用运行等价。

## big.abc：整条件臂覆盖索引（2026-11-13，Codex）

- 接续 `97522142`。新增内部 `SelectionArmCoverage`，将整个条件臂的事件
  census 与既有分配到原始 phi 的区间证明分开。已发布的求值、字段及选择
  归属形成保留原始 op/phi 身份的森林；逆序聚合事件数与支配坐标范围，
  与支配子树总事件前缀计数比较。一次索引后每次查询 O(1)，没有逐根/逐层
  全函数扫描，也没有引入新依赖。
- 真实解码的复制、寄存器偏移、跳转拆块通过；分配前的 `debugger` 保持内层
  对象区间有效，却使整臂覆盖失败。缺字段/选择归属也失败。exact bytes/work
  通过，各少一单位得到对应 typed exhaustion。200/201/400/800 个构造的
  coverage work 为 221529/222636/442929/885729，专项全部通过。
- **索引尚未接入外层选择发现/发布**。它只检查已经发布的 native 归属覆盖，
  不证明原始出口、执行次数、效果/异常顺序、作用域或动态候选依赖就绪。
  下一步需要候选/已证明结构分离与依赖闭合，不能用此 census 单独放宽恢复。
  NavigationBar 与整包目标仍未完成；本次没有新增完整记录。
- source-regression 构建通过；固定回归 **65/65**（166.65 秒）通过。
  新 CLI 与上次整包接受快照 SHA-256 完全相同：
  `ba45d64ebc5bbea69dcb928764ec7479f9bb0566d0fdb921dbf6464bd3d8f4ed`。
  因此本次未重复整包导出；最新接受结果仍为完整 **12,154 / 13,974**，
  拒绝 **1,765**、非执行 **55**。没有恢复暂停的全语料/RSS。
- 证据根 `build/review/codex-big-arm-coverage/`：`regression-build.log`、
  `coverage-build.log`、`coverage-final.log`、`fixed-tests.log`、`identities.json`。

## big.abc：条件构造的原始 phi 出口（2026-11-12，Codex）

- 接续 `d3635c22`。私有对象/索引数组构造现在可由真实操作或原始 phi 边消费。
  原 LiteralPlan 与 canonical use census 保留身份、完整定义和唯一外部观察；
  共同求值域以逆向构造、独立前向区间验证证明分配、条件 RHS、字段和整个
  出口后缀。未伪造操作消费者，也未把对象标记当成移动许可。
- 选择消费者与构造域共享单入口/单后继路径索引，纯跳转拆块不再构成同块
  准入限制。字段前或出口前的外来效果、额外对象观察、错误 phi 归属均拒绝。
  普通对象能输出原生字面量并沿原始 phi 赋值；索引数组无需不正确的源码 Set。
- 整包 **13,974 条，完整 12,154，拒绝 1,765，非执行 55；新增 1、回退 0**。
  新增 CommonInteractiveNoticeVMV2（record 7779474），此前首次失败是
  `checkMyFriend`（method 7780009、pc129）的条件数组构造。两条既有完整源码
  变化已审阅：StockTradeJSAPIPresent 与 StockTradeJSAPIPresentCard 的条件对象
  分步初始化恢复为字面量，原字段求值顺序保持。全部 **12,154** 份源码语法通过。
- 导出、合并及语法检查 **436.0 秒**；两个 CLI 峰值 RSS 保守合计
  **437,911,552 字节**。未提高生产预算，整包迭代仍超过五分钟。
  固定回归 **65/65**（177.45 秒）、专项 **4/4**（15.86 秒）、编译样例
  **73 组、161 个 ABC**（15.132 秒）通过。新四份 ABC 各 **9,702** 个运行差分
  用例通过，覆盖一/两字段、条件数组、getter 次数、抛错、方法替换、receiver、
  falsy/nullish 和属性描述符。旧二进制拒绝四份含条件数组的新样例。
- 六种语义变异全部由 assertion 检出：truthy fallback、重复读取、错误 receiver、
  越出条件范围、字段换序、丢失数组元素。首轮大数组差异格式化时 scope 变异
  进程被终止（-9），不计检出；测试改为逐用例比较后全部重新运行，最终均为
  明确 AssertionError。200/201/400/800 个构造的 work 为
  5998547/6028519/12065826/24272265；复制、拆块和寄存器变换也通过。
- 证据根 `build/review/codex-big-phi-construction/`：`big-final/`、
  `accepted-comparison.json`、`big-final-summary.json`、`12956648.diff`、
  `12957320.diff`、`fixed-tests.log`、`focused-tests.log`、`corridor-test.log`、
  `final-compiled-tests.log`、`fixture-exports.json`、`fixture-runtime.json`、
  `final-mutations/results.json`、`identities.json`。`first-mutations/` 不算最终
  变异验收；临时生产诊断已移除，整包快照与最终 CLI 的 SHA-256 完全相同。
- **目标仍未完成**：NavigationBar 缩减例的内层构造已获得原始 phi 出口证明，外层
  条件选择与该构造的依赖闭合仍缺失，成员调用仍拒绝。后续须按依赖闭合，
  不能固定重跑两遍或按嵌套深度反复全函数扫描；完整条件臂的覆盖证明也不能
  由单个构造区间替代。未恢复暂停的全语料/RSS，未宣称整应用运行等价。

## big.abc：跨 phi 的参数归属（2026-11-12，Codex）

- 接续 `dfadda9e`。`ReferenceArguments` 以共同 alias/活使用索引和缓存使用森林
  替代固定两次传播，接通字段、分配、原始 phi 与外层参数的任意深度祖先。
  字段自身的构造 base 与真正外部观察分开；额外观察切断独占链。该索引只给
  恢复候选，既有范围、效果顺序、引用身份和异常验证仍负责发布。
- 同输入整包 **13,974 条，完整 12,153，拒绝 1,766，非执行 55；新增 1、
  回退 0**。新增 SkinCenterDetailPicPreviewer（record 12746258；此前首次
  失败 method 12748140、pc439）。MessageSender 一条既有完整源码变化已审阅：
  两个构造实参的 nullish 临时赋值改成原生 `??`，读取次数与先后保持不变。
  全部 **12,153** 份发布源码语法通过。
- 导出、合并与语法检查 **433.7 秒**；两个 CLI 峰值 RSS 保守合计
  **506,118,144 字节**，未提高生产预算，整包迭代仍超过五分钟。
  固定回归 **65/65**（176.40 秒）、专项 **3/3**通过；编译样例
  **72 组、157 个 ABC**通过（14.864 秒）。新四份 ABC 各 **3,024** 个运行差分
  通过，覆盖两次不同条件读取、optional/nullish、NaN、getter/coercion 抛错、
  方法替换和 receiver。truthy fallback、重复读取、错误 receiver、延后 callee
  四种变异全部检出。旧二进制拒绝默认及 API12 默认样例，两个 O0 样例原已完整。
- 索引测试覆盖 200/201/400/800 层、透明复制、字面量清单反排、额外观察、
  work/byte 差一预算和 scratch 释放。无复制 work 为
  15114/15189/30114/60114；有复制为 20714/20817/41314/82514。
  这是候选索引单测，不是单凭该索引证明任意深度对象可被完整输出。
- 证据根 `build/review/codex-big-literal-arms/`：`big-final/`、
  `accepted-comparison.json`、`big-final-summary.json`、`source-change.diff`、
  `fixed-tests.log`、`final-focused-tests.log`、`identity-test.log`、
  `final-compiled-tests.log`、`fixture-export-results.json`、
  `fixture-runtime-results.json`、`mutations/results.json`、`identities.json`。
  重新链接的最终二进制与整包快照的所有 Mach-O `__TEXT` section 完全一致，
  记录于 `binary-text-identity.json`；临时诊断已移除。
- **目标仍未完成**：NavigationBar 的条件对象构造仍拒绝。缩减例的内层
  nullish phi 已能恢复，但 statements-form 对象到外层原始 phi 的构造事件
  证明尚未接通。`ObjectConsumer` 的操作消费者接口与外层选择发现的依赖关系
  仍是下一步；不能把本次候选发现扩大当成这个门槛已完成。
  未恢复暂停的全语料/RSS 任务，未宣称整应用运行等价。

## big.abc：normal 条件臂内联合使用（2026-11-12，Codex）

- 接续 `4458530f` 的定位结果（生产代码基线 `cd95e954`）。选择结果既被纯
  谓词测试又沿原始 keep 边保留时，按实际使用清单、共享 phi 的包含森林和
  truth 分区恢复。完整内层 phi 可以位于另一个选择的臂内；空单入口控制块
  由共同控制路径和效果证明连接，不要求测试或转发发生在同一物理块。
- 条件前缀与外层成员调用分别验证求值域，全部通过后共同发布。验证器重建
  前缀清单及效果顺序，拒绝缺失、重复和伪造前缀。范围以同一引用 owner 为界，
  可选臂内另一个调用仍拥有自己的线性参数路径，不因 `prefix_parent` 被排除。
- 最终同输入整包：**13,974 条，完整 12,152，拒绝 1,767，非执行 55；新增 5、
  回退 0**。新增 InputField、APGCSDynamicCardCell、BottomBarButtonOrArrowView、
  TabBarItem、MLSpmUtils。四条既有完整源码文本变化均已审阅：原临时 phi 赋值
  收拢为条件/optional 表达式。全部 **12,152** 份发布源码通过语法检查。
- 导出、合并及语法检查 **428.4 秒**；两个 CLI 峰值 RSS 保守合计
  **501,678,080 字节**，生产预算未提高，整包迭代仍超过五分钟。
  固定回归 **65/65**（177.13 秒）、专项 **2/2**（11.78 秒）通过；新增嵌套
  foreign-effect 反例也独立通过。编译样例 **71 组、153 个 ABC** 通过
  （14.438 秒）。新四份 ABC 各 **2,160** 个运行差分用例通过，提前求值、错误
  truthy fallback、重复 getter、延后 callee 四种变异全部检出。
- `joint_selection_use_test` 覆盖复制、拆块、嵌套完整 phi、共享 phi 分区、
  证书及 AST 变异；200/201/400/800 个条件臂内调用的 work 分别为
  9,870,255 / 9,919,150 / 19,994,230 / 40,511,887。运行差分还覆盖方法替换、
  receiver、抛错、空容器/参数和字段顺序。旧接受二进制拒绝新功能样例；
  单独的 optional 语句缩减例在旧版本完整、首轮失败、最终恢复。
- 首轮 **5 新增、4 回退**，未接受。四条回退已定位为引用范围归属问题并修复，
  最终重新整包验收。证据根 `build/review/codex-big-scoped-joint/`：
  `big-final/`、`accepted-comparison.json`、`big-final-summary.json`、
  `fixture-final-results.json`、`final-mutations/results.json`、
  `final-fixed-tests.log`、`fixed-scope-focused.log`、`final-adverse-test.log`、
  `final-compiled-tests.log`、`identities.json`。`big-first/`、`first-shards/`、
  `first-comparison.json`、`abc_structure-first` 明确属于未接受首轮。
- **目标仍未完成**：NavigationBar 的条件对象字段仍拒绝；本次关闭的是其中
  独立存在的标量选择组合及其引用范围缺口，未把 statements-form 对象构造
  与外层 phi 的事件所有权接通。下一步继续该对象构造问题；未恢复暂停的
  全语料/RSS 任务，也未宣称整应用运行等价。

## big.abc：条件字面量阻塞缩减（2026-11-12，Codex）

- `cd95e954` 后针对 NavigationBar record 4167047 / method 4167593 的实际
  首次失败复核：成员引用 op47 到调用 op125（pc350）经过含条件字段的参数对象。
  临时诊断确认是 **normal flow**，不是 phased flow；两个相关对象仍为
  statements form。诊断已移除，重新构建 `abc_structure` 成功。
- 独立源码缩减共 20 例。14 例对象组合覆盖 normal/try：普通条件嵌套对象
  两例完整；在条件臂内的对象字段加入 optional/nullish 后，余下 12 例拒绝。
  清除诊断后的二进制重跑得到相同结果。另六例 normal 对照中，独立 nullish
  字段、普通嵌套 nullish 字段、条件对象、条件标量 nullish、条件标量 optional
  均完整；条件标量 `a.x ? a.x?.y ?? "0" : undefined` 仍拒绝。
  这是导出能力探测，**不是运行等价性验收**。
- 代码复核明确了须分开处理的组合边界：`ObjectConsumer` 只接收操作 owner，
  不能将仍为 statements form 的对象接入实际 phi 边；`LiteralEventView` 只
  索引 expression form，不能给上述对象提供现成事件证明；普通选择路径的
  子选择入口又要求其前缀已获得求值所有权。对象分配、条件字段、外层 phi
  形成待证明的依赖链。应从实际 def-use/控制依赖组合完整构造事件与选择证书，
  不得直接删除外部使用、覆盖或效果顺序检查。标量 optional+nullish 的失败
  独立存在，不能把所有失败归因于对象路径。
- 证据在 `build/review/codex-big-condition-literals/`：`probes.py`、
  `probes/results.json`、`scalar-probes/results.json`、`navigation-trace.log`、
  `clean-build.log`、`diagnostic-evidence.json`。本轮没有生产语义改动；完整记录数
  仍为 **12,147**。未重跑整包或恢复暂停的全语料/RSS 任务；目标继续开放。
- 后续标量跟踪：`trace2-both.log` 将失败定位到 `FindConditionalExpressions`
  的连续选择路径。可选访问的 phi 同时被 nullish 谓词和原始 keep 边使用；
  路径要求唯一操作消费者，而已有 `JointSelectionUse` 的 keep 是 phi owner。
  仅尝试以原 keep owner 和谓词 ancestry 接通该路径的实验仍拒绝（同一
  CallPlanError:4），没有证明功能修复，已还原。实验差异和结果保存为
  `joint-experiment.patch`、`joint-experiment/manifest.json`。下一实现必须同时
  处理嵌套范围内联合使用的消费者绑定、条件化求值和独立验证；不能只扩大
  路径发现，或把内层条件求值提前到外层条件之前。

## big.abc：混合 phased 条件选择前缀（2026-11-12，Codex）

- 接续 `c4be8da1`。候选发现按原始正常 CFG 后序关闭内层完整 phi 选择，
  通过共同纯谓词 ancestry 和唯一活使用关系接入外层后续测试，保留两个
  原始 phi；不复制共享叶子、不合成替代 Boolean phi。透明 SSA 复制在发布前后
  均从原始唯一使用重建身份；多用、效果、异常及循环仍不能据此取得移动权限。
- 内层前缀绑定真实投影 ControlId 和 join；secondary condition 继承已证明的
  外层执行范围。候选、效果前缀、operand 证书和源码控制分别复核。前缀依赖组
  只有全部取得证书才发布；缺少内层表达式证书时保留原语句绑定。嵌套分支只在
  Commit 放置一次，Before 节点仍参与独立边对应检查。
- 首轮整包出现 **2 条既有完整记录回退**，未接受。依赖组关闭及语句回退修复后，
  对相同 SHA-256 输入重新整包验收：**13,974 条，完整 12,147，拒绝 1,772，
  非执行 55；新增 0、回退 0、既有完整源码文本变化 0**。五条拒绝记录的首次
  失败证据变化，仍计未完成；单独方法探测也未证明其完整，不把失败位置变化
  当作整条记录或函数完成。全部 **12,147** 份发布源码通过语法检查。
- 最终导出、合并及语法检查 **435.9 秒**；两个 CLI 峰值 RSS 保守合计
  **504,414,208 字节**。生产预算未提高；整包迭代仍超过五分钟。
  固定回归 **65/65**（180.00 秒），控制/前缀专项 **4/4**（6.15 秒），
  编译样例 **70 组、149 个 ABC** 通过（15.282 秒）。最终工作二进制与导出
  备份 SHA-256 一致，见 `identities.json`。
- 新增 `mixed_phased_condition_arguments`，当前 SDK/API12 各默认/-O0，
  四份 ABC 各 **1,440** 个运行差分用例通过。覆盖 try/async、混合 AND/OR、
  非布尔值、getter/调用抛错、方法替换、receiver、回调及保留语句的 optional
  前缀；回退缩减例在首轮错误二进制失败、修正版完整。提前求值、重复 getter、
  错误条件、错误 receiver、错误 catch、延后 callee 六种变异全部检出。
  32 个原有条件组合探针全部完整。专项增加复制/拆块 1/200/201/400/800、
  三个 ISA profile、额外效果/逃逸反例及缺失证书、错误执行 owner、伪造 AST。
- 接受输出：`build/review/codex-big-mixed-condition/big-final/`。同目录上一级
  有 `accepted-comparison.json`、`big-final-summary.json`、`failure-changes.json`、
  `fixture-results.json`、`mutations.json`、`final-regression-tests.log`、
  `focused-tests.log`、`final-compiled.log`；`big-first/` 和 `first-shards/`
  是明确未接受的首轮结果。未恢复暂停的全语料/RSS 任务。
- **目标仍未完成**：CallPlanError:4 338 条，TreeObligation:3 98 条，
  InternalValueReason:6 87 条；复杂谓词与有作用的字面量参数组合、未封闭前缀、
  completion/control 等缺口继续开放。另确认既有诊断风险：选择阶段捕获
  TreeStructureError 时，会把非工作限制错误统一显示为资源错误；早期调试中
  ownership 曾显示为 memory_limit。本轮未以该文本驱动恢复，也未将诊断重构
  作为功能前置条件。

## big.abc：混合 phased 条件的共同谓词索引（2026-11-12，Codex）

- 接续 `79970697`。缩减图确认 `a.x || (a.y && a.z)` 在 try 内有两个独立
  phi；内层选择结果经纯转换进入外层第二个测试，不能复制外层共享叶子或
  合成替代 phi。当前候选发现尚不能跨过这一完整内层选择。
- 将普通路径已有的纯消费者 ancestry 提取为 `IndexPredicateRoots`，继续由
  原始 evaluation placement 和 typed 效果确定归属，保持原恢复规则。
  使用线性 memoization；中间值被保留、有可观察效果、可能抛错或形成环时，
  不授予谓词所有权。临时索引销毁后释放活跃预算，保留峰值和累计工作。
- `phase_composition_test` 新增 48 个索引组合：正反操作存储顺序、
  200/201/400/800 规模和六种边界；检查准确归属、线性工作、精确预算及
  少一字节/一步的拒绝。此提交只提供共同证明，尚未扩大 phased 恢复范围。
- 缩减复查：简单 OR 仍完整；混合 AND/OR 仍拒绝于 `CallPlanError:4`。
  **最近整包验收仍为 12,147 完整 / 1,772 拒绝；本次未重跑整包或宣称增量**。
  下一步是按控制依赖顺序发现完整内层选择、绑定 `prefix_parent` 与真实
  ControlId，并贯通 secondary-condition 执行所有权及独立 TreeFlow 验证。
- 构建通过；固定回归 **65/65**（166.89 秒）、含新增组合的
  `phase_composition_test`、编译样例检查（14.549 秒）均通过。
- 构建与验证证据在 `build/review/codex-big-mixed-condition/ancestry-*.log`；
  原始两 phi 诊断及接入点在同目录 `findings.md`、`graph.log`。

## big.abc：phased 短路条件的执行前缀（2026-11-12，Codex）

- 接续 `44878632`。try/async 的短路右侧可能读取属性、比较或抛异常，不能
  直接当作纯分支内联，也不能提到整个选择式入口。新增 typed `ConditionPrefix`
  保留实际标量 branch；共同独占使用索引、效果顺序、值可用性、catch 和异常
  暂存证明决定归属，表达式生成及 TreeFlow 分别检查对应的条件执行位置。
  共享输入保持原选择范围；缺少完整证明时保留原语句决策。
- 索引改为按需建立，销毁后的临时预算正确释放，同时保留峰值及累计工作。
  候选存储按原始 branch Commit 数这一上界预留，避免按全部阶段块放大容量。
  **没有提高生产预算**；1/200/201/400/800 条件及复制变体最终均以默认预算通过。
- 相同 SHA-256 的完整 big.abc 验收：**13,974 条记录，完整 12,142 → 12,147
  （+5），零回退，拒绝 1,772，非执行 55**，可执行记录完整率 **87.27%**。
  FortuneAdBySpaceCodeView、APSGetRunDataExtension 解除条件参数阻塞；EditView、
  PushJSApiExt、ChatMessageFactory 解除既有内存预算阻塞。名称仅作结果索引。
  14 份既有完整源码变化，主要为 if/phi 暂存转为原生条件表达式及临时名称变化；
  已检查原始差异和归一化筛选结果，归一化不作为等价证明。另有 10 条拒绝记录
  首次失败证据变化，仍计未完成。全部 **12,147** 份发布源码通过语法检查。
- 导出、合并及语法检查 **422.8 秒**；两个 CLI 峰值 RSS 保守合计
  **511,950,848 字节**，低于 1 GB，整包迭代仍超过五分钟。固定回归
  **65/65**（174.67 秒）；phased/条件专项 **4/4**（11.81 秒）；编译样例
  **69 组、145 个 ABC** 全部通过（15.030 秒）。
- 新增 `phased_condition_arguments`：当前 SDK/API12 各默认/-O0，四份 ABC
  旧二进制均拒绝，新实现每份 **648** 个运行差分用例通过。覆盖 try/async、
  连续 AND/OR、非布尔条件、getter 抛错、callee/receiver 顺序、方法替换、回调。
  提前求值、重复 getter、错误条件、延后 callee、错误 catch 五种变异被检出。
  `phase_composition_test` 新增 20 个规模/复制/额外效果/外部观察组合，验证线性
  工作增长，并拒绝错误前缀证书及将 RHS getter 提前执行的伪造 AST。
- 最新源码与证据：`build/review/codex-big-phase-condition/big-final/`。同目录上一级
  有 `identities.json`、`accepted-comparison.json`、`source-changes.diff`、
  `big-final-summary.json`、`failure-changes.json`、`remaining-work.json`、
  `regression-final-tests.log`、`targeted-accepted.log`、`compiled-sources-final.log`
  和 `mutations.json`。`big-first/` 与 `interrupted-shards/` 仅保留诊断历史。
- **目标仍未完成**：CallPlanError:4 仍有 338 条，TreeObligation:3 98 条，
  InternalValueReason:6 87 条；混合 AND/OR 的 phased 条件树、其他参数/字面量
  组合及其余 completion/control 缺口继续开放。没有恢复暂停的全语料/RSS任务，
  也未把源码语法与差分样例验收等同于整应用运行等价。

## big.abc：复合短路条件作为选择参数（2026-11-12，Codex）

- 接续 `befcd205`。缩减 CKInputView 的失败后确认，普通路径对
  `o.m(a.x || (a.y && a.z) ? undefined : {value: ...}, later)` 有两项额外限制：
  位于成员读取与调用之间的测试不能拥有内部选择值；选择继续作为下一谓词
  输入的既有证明，仅在存在 joint-use 任务时启用。移除这两项准入条件，
  由唯一 def-use、完整子选择、纯谓词 ancestry 和原始控制归属决定组合。
  原始 phi、边、效果、callee/receiver 及后续消费者检查保留。
- 相同 SHA-256 的完整 big.abc 验收：**13,974 条记录，完整 12,131 → 12,142
  （+11），零回退，拒绝 1,777，非执行 55**。新增含 CKInputView、
  B2HWorkletMessageHandler、HHeaderView、XRiverTabBarComponent 等；名字仅作结果索引。
  17 份既有完整源码发生文本变化，主要为嵌套 if/phi 暂存恢复为原生选择与
  短路表达式及其临时名称变化；已抽查原始差异并查看归一化筛选后的改写。
  归一化仅用于差异筛选，不作为语义等价证明。另有 7 条拒绝记录的首条失败
  证据变化，仍计为未完成。全部 **12,142** 份发布源码通过既有语法检查。
- 导出、合并及语法检查 **420.3 秒**；两个 CLI 峰值 RSS 保守合计
  **512,851,968 字节**，低于 1 GB。固定回归 **65/65**（175.03 秒）；
  控制/选择专项 **5/5**，包含复制、拆块、200/201/400/800、额外效果及错误
  归属反例；编译样例 **68 组、141 个 ABC** 全部通过。
- 新增 `compound_condition_arguments`：当前 SDK/API12 各默认/-O0，四份 ABC
  旧二进制均拒绝，新实现每份 **936** 个差分用例通过。覆盖真假及非布尔
  保留值、两种短路优先级、getter/调用抛错、方法替换、共享值和回调捕获。
  提前求值全部条件、错误优先级、延后 callee、把保留值布尔化四个变异被检出。
- 最新源码与证据：`build/review/codex-big-condition/big-final/`；同目录上一级
  包含 `identities.json`、`accepted-comparison.json`、`failure-changes.json`、
  `source-changes.diff`、`big-final-summary.json`、测试日志、`mutations.json`
  和更新后的 `remaining-work.json`。
- **目标仍未完成**：`CallPlanError:4` 340 条、`TreeObligation:3` 97 条、
  `InternalValueReason:6` 87 条，主要 completion 类别仍为 72/70 条。
  phased 的右侧有副作用测试仍缺每个测试独立的条件前缀归属。单纯放宽
  候选发现的纯度检查不足以解决该问题，实验已撤回，未删除其暂存/异常检查。
  全语料批跑仍未恢复；源码语法通过也不代表整应用运行等价。

## 字面量分支：由唯一 phi 观察证明归属，解除消费位置限制（2026-11-12，Codex）

- 接续 `a0365bb0`。`IndexNestedLiteralInputs` 原先只由未满足成员引用的外层
  对象参数及其字段 phi 触发；改为 `IndexLiteralArmInputs`，对原始活 phi
  输入按需建立共同 `LiteralArmIndex`，验证构造身份、唯一观察、事件覆盖、
  原始退出边、顺序与异常状态。候选范围不再取决于后续消费位置；后续选择及
  消费者组合仍须分别证明，没有撤掉私有性或效果检查。
- 新增 `phased_literal_consumers`：直接成员/普通调用、返回、赋值及共享使用，
  try/async，含捕获闭包及后续参数。当前 SDK/API12 各默认/-O0 四份 ABC，
  每份 **288** 个差分用例；旧二进制四份均拒绝，新实现全部通过。分支选错、
  延后 callee、延后写入基对象、丢失共享身份四个变异均被检出。
  底层新增 **20** 组直接分支森林（1/200/201/400/800、拆块、寄存器重排），
  独立验证拒绝删除归属证据，额外逃逸继续被拒绝，已有预算/异常反例保留。
- 验证：字面量专项 **4/4**；固定回归 **65/65**（179.84 秒）；编译样例
  **67 组、137 个 ABC** 全部通过。相同输入整包导出、合并及语法检查 **435.0 秒**，
  两个 CLI 峰值 RSS 保守合计 **494,387,200 字节**。
- **big.abc 的完整记录数未增加**：仍为 **12,131 / 13,974**，零回退，拒绝
  **1,788**，非执行 55；拒绝记录的首条失败证据也未变化。已有完整源码中
  6 份文本变化，已查看全部差异：其中 2 份将分支赋值恢复为原生条件表达式，
  其他为临时名称变化。全部 12,131 份发布源码语法检查通过，不代表整应用等价。
- 本地证据及最新源码：`build/review/codex-big-object/` 下的 `big-final/`、
  `accepted-comparison.json`、`failure-changes.json`、`source-changes.diff`、
  `big-final-summary.json`、各测试日志及 `mutations.json`。
  继续缩减真实阻塞点后确认：`a.x || (a.y && a.z)` 作为条件表达式的谓词，
  即使两分支只返回常量，也在普通与 phased 成员参数中被拒绝；phased 的
  双项 `a.x || a.y` 同样拒绝。`condition-probes/results.json` 保存 32 组对照。
  这是条件控制组合的剩余缺口，不是对象构造私有性问题；目标继续保持未完成。

## big.abc：私有展开数组的成员接收者与普通操作数（2026-11-12，Codex）

- 接续 `858c3199`。已证明的私有数组初始化原先只能内联到 APPLY 数组参数，
  使 `o.m(a, b, [x, ...args].join(" "))` 的外层成员调用被拒绝。
  现在普通规划、独立验证与 phased 融合由共同使用次数、成员引用、完整构造
  区间、效果及异常顺序决定消费者；删除专用候选索引。外层字面量已有的
  操作数归属 pin 保留，没有增加名字、指令序列、邻接或同块恢复条件。
- 相同 SHA-256 的完整 big.abc 验收：**13,974 条记录，完整 12,125 → 12,131
  （+6），零回退，拒绝 1,788，非执行 55**。新增包含四个 Logger、
  FortuneServiceAreaViewV2 和 DeCAuthTextField；这些名称仅是结果索引。
  已有完整输出 10 份变化，已查看全部差异：数组暂存合回原生属性赋值，
  以及相关临时名称变化。所有 **12,131** 份发布源码通过既有语法检查。
- 两个有界分片的导出、合并及语法检查共 **429.6 秒**；两个 CLI 实测峰值
  RSS 之和 **522,731,520 字节**，是同时运行 CLI 的保守上界，低于 1 GB。
- 验证：固定 `source-regression -j 1` **65/65**（177.92 秒）；数组、phased、
  APPLY/construct/spread 定向 **10/10**。既有底层测试覆盖复制、拆块、晚操作数、
  200/201/400/800 规模、逃逸/异常暂存以及伪造构造顺序等反例。
  `compiled_sources_test.py` **66 组、133 个 ABC** 全部通过；新增默认/API12 各
  默认与 -O0 四份 ABC，每份 **220** 个差分用例，覆盖普通/async/try、共享数组、
  getter/迭代/调用/写入抛错，以及迭代期间替换外层方法和写入基对象。
  接收者丢失、重复迭代、延后 callee、延后写入基对象四个变异均被检出。
- 本地最终源码：`build/review/codex-big-call/big-final/`；证据包括同目录上一级的
  `identities.json`、`accepted-comparison.json`、`source-changes.diff`、
  `big-final-summary.json`、`regression-tests.log`、`targeted-tests.log`、
  `compiled-sources.log` 和 `mutations.json`。
- **目标仍未完成**：`CallPlanError:4` 仍有 354 条，`TreeObligation:3` 98 条，
  `InternalValueReason:6` 87 条，两个 `CompletionPortError` 类别为 72/70 条。
  `remaining-work.json` 已更新；独立复现已确认条件分支对象及嵌套对象/选择参数
  的剩余组合缺口，尚未修改其生产实现。不把源码语法通过当作整应用运行等价。
  全语料批跑仍未恢复，本轮只运行 big.abc、固定回归及上述定向验证。

## big.abc：原生 await 操作数及挂起暂存边界（2026-11-12，Codex）

- 接续 `5712f759` 和工作区中未提交的 `await_call_arguments` 改动。`FuseSemantics`
  允许 await 的唯一值使用进入原生操作数；继续由共同 def-use、corridor、效果顺序和
  final-root catch 证明决定归属。内联消费者仍须验证其操作数，不改变 yield 的支持边界。
- 修正初版的两条整包回退：直接扩展共用 `Expression` 分类，会改变 phi-input await
  对此前调用的吸收，导致 9081279 回退；现在值融合与前缀/phi-input 归属分开。
  9928349 则暴露已有 `ExceptionCopyEmission` 不支持包含挂起点的暂存组；共同融合
  检查保留需要 catch 副本的挂起边界。这个限制是输出表示缺口，不是 JS 语言限制，
  未撤掉异常暂存验证。两条记录均重新完整输出。
- 完整重跑：相同输入 SHA-256 `d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`，
  **13,974 条记录，完整 12,108 → 12,125（+17），零回退，拒绝 1,794，非执行 55**。
  已有完整输出有 282 处文本变化；其中包含临时名称变化和把 await 暂存合入属性赋值等
  原生表达式。文本归一化只用于筛选差异，不作为语义等价证明；已抽查实际改写。
  所有 12,125 份发布源码通过既有 JS/ArkTS 语法检查，不据此声称整应用运行等价。
- 最终导出采用两个独立输入副本、两个有界分片，合并时逐 entity 对齐原清单并拒绝
  文件冲突。导出、合并和语法检查共 432.7 秒；两个反编译 CLI 的实测峰值 RSS 之和
  **518,012,928 字节**，是同时运行两个 CLI 的保守上界，低于 1,000,000,000 字节。
- 验证：固定 `source-regression -j 1` **65/65**（178.43 秒）；phase/suspension 定向
  **4/4**；底层 **216** 组，包含 200/201/400/800 个空块、额外效果、多用、不同
  handler、phi-input、原始及统一 catch 暂存，并拒绝伪造合并。
  `compiled_sources_test.py` 覆盖 **65 组、129 个 ABC**；await 默认与 -O0 差分每组
  **71** 个用例，覆盖接收者、挂起期间方法/写入基对象被替换、getter/setter 抛错、
  Promise/thenable 拒绝及读取 then 抛错。延后 callee、丢失接收者、丢失 await 三个变异被检出。
- 本地证据：`build/review/codex-big-resume/identities.json`、`accepted-comparison.json`、
  `big-final-summary.json`、`accepted-*-tests.log`、`accepted-compiled-sources.log`。
  最终源码及逐记录状态在 `build/review/codex-big-resume/big-final/`。
- **目标仍未完成**：1,794 条仍拒绝，首要类别是 `CallPlanError:4`（360 条），其次
  `TreeObligation:3`（98）、`InternalValueReason:6`（87）、两个 `CompletionPortError`
  类别（72/70）。后续继续按共同分析恢复，不能把这些拒绝当成完整源码。
  全语料批跑没有恢复，本轮只验证 big.abc、固定回归及上述定向样例。

## big.abc：phased 中 TDZ 检查过的较早参数后跟选择参数（`L.error(TAG, ev?.n)`）（2026-11-12，cc）

- 现象：`TAG` 是闭包捕获的 `const`，读取后的 TDZ 检查已被单元证明消除。选择证明自己的使用索引（`uses_`）与较早操作数的定位（`uses_of`）仍把这次检查算作第二次使用，`EarlierOperand` 不成立，`TAG` 被当成前缀快照，作用域检查拒绝。
- 修正：选择证明的使用索引跳过已消除的单元检查（同一原因，原先 `Scope` 中的单独例外随之并入）；`uses_of` 返回规范使用：沿寄存器复制前进、跳过已消除的检查。
- 证据：fixture `phased_guarded_selections` 新增 `direct`（try 与 async，默认与 -O0，各 50 个用例；上一提交的二进制拒绝）。big.abc 12,103 → 12,108（+5），零回退、零文本变化；cohort 零回退；ctest 仅两个已知失败（另一个并行负载失败单独重跑通过）。
- 回退分析：第一版也让谓词前缀索引跳过已消除的检查，门禁发现 3 条回退（9530596、9588723、9943442，`TreeFlowError` 结构：同一表达式被两处拥有）：读取进入选择前缀后，检查节点仍引用同一表达式。二分定位后撤回该改动（它对目标形状本无作用：无操作数的读取不是谓词前缀候选），回退全部恢复；代价是 11010060 不再通过。开发轮次的 2000 条抽样没有覆盖这 3 条，门禁捕获。
- 剩余：`L.error(TAG, "illegal: " + ev?.eventName)`（`ev` 也是 TDZ 检查过的 `let`，在 `+` 中作选择基）：无操作数的读取不能成为谓词前缀，组合在它处停止。

## big.abc：phased 中 TDZ 检查过的绑定与选择、`+` 操作数中的嵌套 `??`（`CallPlanError` 4）（2026-11-12，cc）

- 现象（phased：try/async）：
  1. `L.e(ev?.n)`，`ev` 是闭包捕获的 `let`：读取后的 TDZ 检查已被单元证明消除（`kCellGuard`），但选择的作用域检查仍把这次检查当成另一个消费者对前缀快照的读取，拒绝（`kScope`）。
  2. phased 的使用计数（`IndexEvaluationUses`）只在普通流程跳过已消除的单元检查，phased 中 `L.error(TAG, "x" + ev?.n)` 的 `TAG` 读取因此成为多用的根快照，参数无法组合。
  3. `"x" + (e?.stack ?? "")`：外层 `??` 的测试读取内层可选链保存的值；`+` 作为选择的消费者时，组合证明从调用回溯，在消费完外层选择的事件后停在内层选择的合并点，拒绝。
- 修正：
  1. `Scope` 检查前缀值的使用时跳过已被单元证明消除的 TDZ 检查（`IsInitializedCellGuard`）。
  2. phased 的规划与验证也把已消除的单元检查排除在可见使用之外（与普通流程一致）。
  3. `Compose` 消费一个选择区域后，若紧接着到达的是外层测试读取的已保存内层选择（已提交、在 `saved_selections` 中）的合并点，用相同的条件（两个分支进入合并点、抛出者同一 catch、拥有的事件按序）一并消费，再继续回溯。
- 证据：新增 fixture `phased_guarded_selections`（默认与 -O0，各 30 个用例）、`phased_nested_nullish_operands`（默认构建，32 个用例；-O0 的寄存器复制形状与既有 phased `??` 相同尚不支持）；上一提交的二进制均拒绝。big.abc 12,079 → 12,103（+24），零回退；163 处文本变化中 128 处只是重命名，其余是删除已被证明初始化的 `let` 上多余的单独读取语句（如 `$local16;`、`bufferSize;`，过去因 TDZ 检查被计为第二次使用而保留）并重命名。cohort 零回退，15 个文件同类变化。ctest 仅两个已知失败。门禁 10 分钟。
- 检查缺口：调查中曾尝试允许调用自身读取前缀快照，输出把 `TAG` 参数打印成 `void 0` 却通过了全部检查；该放宽已撤回，但说明前缀快照被调用读取时缺少独立的对应检查，需要补上。
- 剩余：`L.error(TAG, ev?.n)`（TDZ 检查过的较早参数直接后跟选择参数）：选择证明自身的使用索引仍把已消除的检查算作第二次使用，`EarlierOperand` 因而不成立；三环 phased 链；-O0 寄存器复制形状。

## 工具：`abc_structure --shard K/N`、`--entities FILE`（2026-11-12，cc）

- 目的：缩短验证轮次。big.abc 单进程全量导出约 12 分钟（Release 与 Debug 相同，单线程计算受限）。
- 内容：`--shard K/N` 只导出索引模 N 余 K 的记录，`--entities FILE` 只导出列出的记录实体（十进制，每行一个，不能为空）；仍为所有记录建立索引，每条记录的输出与全量导出逐字节相同。非法分片（`2/2`、`1/0`、`x/2`、缺少 `/`）和空列表在访问前报用法错误。`structure_cli_test` 覆盖这些情形。
- 证据：10 个分片合并后的记录清单与全量导出相同、文件零差异。每个分片读取各自的输入副本时，全量 big.abc 为 2 分 52 秒（共用同一文件时内核争用使系统时间达 966 秒，副本后为 129 秒）；失败记录加 2000 条通过记录的抽样为 72 秒。

## big.abc：后缀提议经寄存器复制计数读取者、谓词快照区间、成批撤回（2026-11-12，cc）

- 现象：
  1. 未被值简化消去寄存器复制的方法里，ToNumeric 的旧值经别名复制才到达消费者；标记只数直接读取者（跳过复制），得到 0 个其他消费者，后缀从不标记。
  2. `if (!o.m(a[i++]))` 循环中，谓词快照的区间证明按操作数事件，仍把被吸收的 `inc`（保守地标为用户代码）算作独立事件，区间断开。
  3. 一个方法里多个后缀的旧值无法内联时，逐个撤回两次就用完，最后全部丢弃。
- 修正：
  1. 标记前一次线性预扫描：按操作数的别名根把非复制所有者的活读取串成链，旧值消费者与新值读取都在这条链上判断。
  2. 谓词快照的 `Events` 对 `kPostfixUpdate`/`kCellUpdate` 计 0（与主规划一致，它们在转换自身的表达式里发生）。
  3. 带标记的尝试在内联决定之后、验证之前收集所有旧值未成为内联操作数的后缀（含被吸收单元更新），以此报告失败；重建时一次排除全部，尝试次数不变。
- 证据：fixture `postfix_update_arguments` 新增 `pack`（默认与 -O0，各 132 个用例；上一提交的二进制拒绝）。big.abc 12,076 → 12,079（+3，含 6096796），零回退；640 处文本变化是更多位置采用后缀形式（如 `$value45 = $phi1 = $phi1++, ++$value45; $a[$phi1] = v; $phi1 = $value45` 变为 `$a[$phi1++] = v`，抽查确认求值顺序与值不变）。cohort 零回退、零变化；ctest 仅两个已知失败。
- 剩余：phased 流程中的后缀（3909044 的 `o.m(a[i++], a[i++])` 在 try 方法内）；4978893 越过后缀，失败移到另一方法的 for-of 事件归属。

## big.abc：被捕获变量的后缀更新作为调用参数（`o.m(x++)`）（2026-11-12，cc）

- 现象：闭包捕获的变量 `x` 上的 `o.m(x++)` 编译为 LDLEXVAR → TONUMERIC → INC → STLEXVAR → CALL。单元写入是根语句，落在被调用者读取与调用之间，调用计划拒绝。
- 修正：新增 `EvaluationKind::kCellUpdate`。普通流程中同一块内相邻的 LexicalLoad(c) → ToNumeric → inc/dec → LexicalStore(c)（中间只有别名或已消除的纯操作，读取结果只被 ToNumeric 使用，`inc` 结果只被同一单元的写入使用，写入不是延迟声明，ToNumeric 的旧值另有一个在写入之后的消费者）恰好是原生 `x++` 的语义（读、ToNumeric 调用 `valueOf`、写回旧值 ±1），于是读取、更新、写入被吸收，ToNumeric 内联打印为单元绑定上的 `x++`/`x--`。验证器、`TreeFlow`（原生更新只能出现在被吸收的转换上，符号是该单元的绑定、方向一致）、`TreeOperands`（读取与写入的单元引用都指向这个更新表达式）与 `lexical_stores`（无表达式的写入以其记录的单元引用对应到该更新）各自重新核对。它和普通后缀一样是可撤回的提议。
- 证据：fixture `postfix_update_arguments` 新增 `captured`、`capturedDown`、`counter`（默认与 -O0，各 120 个用例；上一提交的二进制拒绝）。把方向固定为递增的变异被差分检查捕获。big.abc 12,075 → 12,076（+1，11118099），零回退、零文本变化；3956114 越过此处，失败移到另一方法的不同形状。cohort 零回退、零变化；ctest 仅两个已知失败。
- 剩余：`let` 绑定在读取与写入之间有 TDZ 检查的形状；phased 流程中的后缀更新。

## big.abc：后缀提议按更新撤回（`a[i++] = s.charCodeAt(j++)`）（2026-11-11，cc）

- 现象：复制循环 `while (n--) a[i++] = s.charCodeAt(j++)`。`i++` 的旧值是写入的键，消费者在调用之后，键不能跨调用内联，带标记的计划在 `i` 的后缀上失败；整体撤回又丢掉了本可成立的 `j++`，调用计划拒绝。
- 修正：带标记的计划若在某个 `kPostfixUpdate` 上失败（证据给出该操作），只排除这一个更新再试一次；仍失败才不带任何后缀标记重建。尝试次数固定（最多三次加赋值值回退），后缀提议占两份工作预算，保持线性。
- 证据：fixture `postfix_update_arguments` 新增 `copy`（默认与 -O0，各 84 个用例；上一提交的二进制拒绝该记录）。big.abc 12,068 → 12,075（+7），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败。
- 剩余：被闭包捕获的变量 `o.m(x++)`（LDLEXVAR → TONUMERIC → INC → STLEXVAR，需要原生 `x++` 作用在单元绑定上）；phased 流程中的后缀更新。

## big.abc：后缀更新作为调用参数（`o.m(i++)`，`CallPlanError` 4）（2026-11-11，cc）

- 现象：`o.m(i++)`、`o.m(a[i++])`、`while (…) o.m(a[i++])`。旧值由 ToNumeric 产生、被调用消费；`inc` 的新值只能作为根语句落在被调用者读取与调用之间，于是被调用者读取无法内联，调用计划拒绝。
- 修正：新增 `EvaluationKind::kPostfixUpdate`。普通流程中，`inc`/`dec` 的输入是同一块内紧邻（中间只有别名或已消除的纯操作）的 ToNumeric，且该 ToNumeric 只有一个更晚的其他消费者时，`inc` 不再求值：ToNumeric 打印为 `($u = i, $u++)`（方向随 `inc`/`dec`），`inc` 的结果绑定到同一个 `$u`。数值已知的 ToNumeric 作为后缀来源时也使用这个暂存（`NumericScratch`）。新值的读取必须在旧值的消费者之后（同一消费者内则须是更后的操作数）；验证器另外要求读取时 ToNumeric 表达式已经完成，`TreeFlow`/`TreeOperands` 独立核对暂存符号、后缀形式与方向。后缀标记是可撤回的提议：带标记的计划失败就不带标记重建（与赋值值提议相同的模式，各自占一份工作预算）。
- 证据：新增 fixture `postfix_update_arguments`（默认与 -O0，各 72 个用例，含字符串、BigInt、`valueOf` 对象与循环；修复前拒绝）。两个变异（丢掉 `dec` 方向、改成前缀）均被捕获，后者也被检查拒绝。big.abc 12,062 → 12,068（+6），零回退；646 处文本变化都是旧的 `$v = $x = $x++, ++$v; … $a[$x]` 改成 `$a[$x++]` 或 `($u = $x, $u--) > 0` 这样的后缀形式（抽查确认读取顺序与值不变）。cohort 零回退、零变化。ctest 仅两个已知失败（`push_graph_source_test` 并行负载下超时一次，单独重跑通过）。
- 回退分析：第一版在内联决定之前无条件标记，641 条记录因旧值的消费者无法内联（中间有 TDZ 检查）而违反计划义务，6 条与谓词快照冲突，共 647 条回退。改为可撤回提议后全部恢复。
- 剩余：phased 流程（async、try、for-of 关闭）中的后缀更新，每个可能抛出的操作都结束一个块，ToNumeric 与 `inc` 不在同一块；`o.m(i++, i)` 在谓词快照验证中失败（修复前同样失败，与后缀无关）。

## big.abc：嵌套数组字面量参数、phased 两环可选链（`CallPlanError` 4）（2026-11-11，cc）

- 现象：
  1. 普通流程 `o.m(new Map([["K", a ? "t" : "f"]]))`、`o.m(g([[x ? 1 : 2]]))`：字面量引用路由只认单对象字面量组（`LiteralAllocation` 要求 `object_count == 1`），嵌套数组的组有多个对象，调用的区间里找不到选择。
  2. async/try 中 `o.m(a?.b?.c)`：phased 区域发现的臂遍历遇到嵌套分支就放弃；内环与外环共享合并点（phi 有三个输入），内环单独也不完整，嵌套发现又不支持共享臂。
- 修正：
  1. `LiteralAllocation` 接受多对象组（与 `ObjectRoute` 相同），`ReferenceObject` 按字段自己的所属分配判断按索引写入。
  2. `FindPhasedPhiSelections` 第一轮允许只覆盖部分合并点的区域（`complete_phi = false`）；若存在这种区域，再按块逆序做若干轮（上限 16，保持线性），臂遍历遇到已发现、共享合并点的内层区域头时把它作为子选择，子选择之前的操作必须是内层自己的测试，或（仅选择前缀域）在操作数证明同一份前缀索引里属于内层的被测读取。只有另一臂是 `undefined`（`?.` 的短路值）时才这样嵌套。最后删除未被认领的不完整区域。区域头索引只在确有不完整区域时才分配。
- 证据：新增 fixture `selection_nested_literal_arguments`（默认与 -O0，各 96 个用例，修复前拒绝，3 个变异全部捕获）、`phased_optional_chains`（默认与 -O0，各 36 个用例，修复前拒绝，3 个变异全部捕获）。big.abc 12,033 → 12,062（+29），零回退；2 处文本变化是 phased 中原先展开成 `if` 的两环可选链折叠为条件表达式（读取次数与顺序不变）。cohort 零回退、零变化。ctest 仅两个已知失败。
- 回退分析：第一版对所有 phased 方法都运行嵌套轮次并按轮重算前缀索引，导致 5 条记录回退（内存预算 1 条、打印预算 1 条；把 `arr?.length ?? 0` 这种复制右臂的 `??` 当成链，与原位 phi 绑定冲突 3 条），`selection_module_test` 超出字节预算。改为：只有存在不完整区域才运行；只认 `undefined` 短路臂；谓词前缀域不计算索引（不接受被保留的读取）；区域头索引延迟分配。曾尝试用局部的使用归属判定代替前缀索引，结果它接受的读取不在操作数证明的前缀里，读取仍作为语句单独发射，引入 1 条新回退（10815295，`TreeFlowError` 6），已改回与操作数证明共用前缀索引。全部回退恢复，`selection_module_test` 通过。修复过程中临时加的三个保护（绑定路由排除、链式测试排除、只暴露已采用的链）复核后均不需要，已撤回。
- 剩余：三环及以上的 phased 可选链（中间环的被测值另有观察在更内层子区域的前缀里）；外环打印为条件式而不是 `?.`（语义等价）；条件臂内对选择再调用（`a ? g(a?.x) : ""`）需要臂内引用路由。

## big.abc：phased 中 `throw` 的组合根、只被证明守卫读取的值、复制右臂的 `??`（`CallPlanError` 4）（2026-11-11，cc）

- 现象（用 `abc_semantic --record-source` 在真实记录 DownloadUtil 上定位）：
  1. `throw o.m(T, \`${X.p}\`)`：`throw` 是 `kAlwaysThrow`，`EvaluationMayThrow` 只认 `kMayThrow`，组合认为根不会抛，拒绝收入会抛的子表达式。
  2. phased 的使用计数不排除已证明初始化的单元守卫（普通流程排除），`TAG` 这类词法读取因此被记为多次使用，不能进入 checked 组合。
  3. `o.m("k", a.b ?? 1)`、`o.m(a.b ?? d)`：编译器把右臂复制到两个判空分支，undefined 判空落在嵌套子区域里，`Scope` 只登记了本区域分支；合并点的第三条入边也不是记录的 keep/evaluate 边。
- 修正：`EvaluationMayThrow` 改为“不是 `kImpossible`”；checked 组合的 `Eligible` 接受“除已证明守卫外只有这一个可见使用”的根（`GuardOnlyUses`，穿过别名拷贝）；`Scope` 递归登记子区域的分支与条件（索引首次需要时才建），前缀快照的 phi 使用接受任一流入闭合 join 的边。
- 证据：新增 fixture `phased_guarded_throw_arguments`（默认与 -O0，修复前拒绝，用全局 getter 观察参数求值时机，2 个变异全部捕获）；`phased_nullish_selections` 增加 `?? 1`、`?? d`（1280 个用例，修复前拒绝，2 个变异捕获）。big.abc 12,021 → 12,033（+12），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败。
- 剩余：DownloadUtil 中 try 内的守卫读取需要局部异常暂存（`NeedsLocalStage`），仍拒绝；调用参数中的后缀自增 `o.m(i++)`。

## big.abc：phased 中的普通调用参数、可选调用与 `??`（`CallPlanError` 4）（2026-11-10，cc）

- 现象（均在 async 函数或 try 内，即 phased 图）：
  1. `o.m(g(a || b))`：内层是普通调用（callee 是全局/模块/词法读取），选择操作数路由只接受成员调用，直接拒绝。
  2. `o.cb?.(v)`：可选调用要求成员读取是谓词快照，而谓词快照只在普通流程构建；phased 图里读取会抛异常，单独成块，第一次判空在后继块。
  3. `o.m((a || b) ?? d)`、`o.m(x?.y ?? d)`：phased 的链式测试只认 ToBoolean/取反，`??` 的严格判空和条件分支都不算。
- 修正：
  1. `OperandSelections::Check` 与 `Ancestors` 接受普通调用：callee 是全局、模块或词法读取的根值时，与成员 Reference 一样在参数之前内联求值。
  2. phased 流程只为“可选调用的成员读取”构建谓词快照：读取的使用只有对 null/undefined 的严格比较和一次调用的 callee（穿过别名拷贝，允许异常边上的 phi 使用），且读取与第一次判空之间只隔单边、纯操作的 phase 块（`Corridor`）。先做不分配内存的预扫描，没有可选调用时整个遍历跳过。`call_plan` 在 phased 中用同一判定（`PhasedGuardedCallee`）。验证不再限定普通流程，走廊快照直接计为已消费。
  3. `ChainedTest` 接受对 null/undefined 的严格比较，区域的条件分支也算选择分支；内层值被两次以上测试读取时按上一节的保存型选择处理（`($phi = a || b) ?? d`），树流与边拷贝校验接受保留边读取保存的符号。
- 证据：新增 fixture `phased_plain_call_selections`（默认与 -O0，各 864 个用例，用 `globalThis` 上的 getter 记录 callee 读取时机，修复前拒绝，3 个变异全部捕获）、`phased_optional_calls`（仅默认构建，96 个用例，修复前拒绝，4 个变异全部捕获）、`phased_nullish_selections`（仅默认构建，768 个用例，修复前拒绝，4 个变异全部捕获）。完整版本：big.abc 11,972 → 12,021（+49），零回退；49 处文本变化：16 处为编号顺延或等价内联（如 `px2vp($value3?.…)` 直接内联，求值顺序不变），其余为 `const $phi = x?.y; a = $phi ?? d` 合并成 `a = ($phi = x?.y) ?? d`。cohort 零回退、零变化。ctest 仅两个已知失败。
- 回退分析：中间版本 `selection_module_test` 在 201 次重复时超出字节预算（新的 phased 快照遍历总是分配整套数组）；加了预扫描后恢复。
- 剩余：-O0 下可选调用与 `??` 的寄存器拷贝不进别名表（在异常路径上有可观察身份），需要下游整体沿拷贝回溯，未做；try 中带成员读取的链、条件表达式作为 `??`/`||` 的内层（基线即失败，`kScope`/`TreeObligation` 10）；参数直接被 `??` 测试并保留；callee 是参数或局部变量的普通调用。

## big.abc：可选链的基值是条件或短路表达式（`CallPlanError` 4）（2026-11-10，cc）

- 现象：`o.m((c ? a : b)?.size)`、`o.m((a || b)?.f())`。内层选择的值被 `?.` 的两次判空和守卫分支里的成员读取共同使用，不是单一使用，只能拆成语句，语句又打断了 callee `o.m` 的内联。
- 修正：选择值在第一次判空处保存——`o.m(($phi = a || b)?.c)`，其余读取改读同一个符号。计划里新增 `saved_selections`，由所属路由各自证明：普通流程在 `FindJointSelectionUses` 里接受“判空 + 守卫分支内的成员基址/接收者”这类使用（`snapshot` 证明，首个判空必须在 join 块），phased 流程在 `OperandSelections::Guarded` 里识别同样的形状（允许 join 到下一个区域头之间的纯 phase 块，以及 -O0 的寄存器拷贝 `sta v`，后者走已有的 `phase_transports`）。森林、绑定、`TreeFlow`、操作数校验与 origin 校验按同一表处理。顺带补上：数组字面量元素作为联合使用的归属（`LiteralBase`、`ReferenceObject` 接受按索引写入的数组），被条件分支消费的选择值沿分支所在区域的合并值继续向上归属（`!(a || b)?.c`、`(a || b)?.c ? x : y`），`o.m(x).n(y)` 中作为下一个 callee 基址的调用在外层区间不覆盖它时保持独立的根。
- 证据：新增 fixture `selection_optional_arguments`（默认与 -O0，各 1872 个用例，含 async 与 try，比较 getter、成员读取和调用顺序；修复前拒绝；5 个变异全部捕获）。big.abc 11,963 → 11,972（+9），零回退；1 处文本变化是语义等价的 `await ($phi0 = $value8?.context)?.windowStage…`（原先先拆成语句）。cohort 零回退、零变化。ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 回退分析：第一版把“作为下一个 callee 基址的调用”一律切为独立根，导致 `o.p(1).q(c, new Map().set(a ?? "").set(b ?? ""))` 这类嵌套在外层调用参数里的链回退（big.abc 2 条）；改为仅在链最终所属调用的 callee 读取晚于它时才切开，两条恢复。`selection_module_test` 在 200 次重复时超出字节预算：`Guarded` 的区域头索引改为首次需要时才建，并用 4 字节下标。`joint_selection_use_test` 中篡改的证明在比对前被用于索引：`FindSelectionExpressions` 增加参数，提议搜索不再读取计划里已提交的联合证明。
- 剩余：`CallPlanError` 4 仍有 556 条，是“callee 读取与调用之间有无法内联的东西”的兜底类别。按指令窗口分类：phased 中的可选调用 `o.cb?.(v)`（谓词快照仍限普通流程）、phased 中 `x?.y ?? d`、TDZ 空洞检查、参数中的 `await`、`!!`/真值链、`++`/`--` 等。

## big.abc：`??` 的左操作数是条件表达式（`CallPlanError` 4）（2026-11-10，cc）

- 现象：`o.m((c ? a : b) ?? 1)`。内层条件的值被 `??` 的两次判断和保留边使用，不是单一使用。有一臂是裸边时，内层条件不能成为区域，只能拆成赋值语句，语句又打断了 callee 的内联。
- 修正：`logical_regions.cc` 的裸边条件接受 joint 使用的值（已由 `FindJointSelectionUses` 证明它的判断和保留边都属于同一个调用）。
- 证据：新增 fixture `selection_nullish_arguments`（默认与 -O0，各 1000 个用例，比较 getter、条件臂和调用的顺序，修复前拒绝，3 个变异全部捕获）。`joint_selection_source_test` 的默认构建 `booleanConjunction`、`booleanNormalized` 原先断言被拒绝，现在能输出并走行为对照（场景 35000 → 49000）。big.abc 11,954 → 11,963（+9），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：`o.m((c ? a : b)?.size)` 仍被拒绝。

## big.abc：`try` 结尾的短路条件；`for…of` 的字面量和 catch 内退出（`ExceptionControlError` 6、`ExpressionError` 3、`CompletionPortError` 2、7）（2026-11-10，cc）

- 现象：
  - 循环内 `try` 以短路 `if` 结尾时，规划阶段把 join 记成“出口标记”，而校验视图的节点数更少，标记没被识别。
  - `for…of` 里 `return 1` 这样的字面量经 close 事件内的 `mov` 传递，校验和表达式生成都拿不到值。
  - `catch` 里的 `return`/`break` 带内联 close 副本：这个 `try` 被当成与 close 重叠；用户 catch 的值被 close 认领；外层 close 被内层 close 支配时取到了内层的守卫。
- 修正：出口标记按“超出节点范围”判断（`control_verify.cc`）。`close_boundary.cc` 在 close 副本只出现在 handler 时放行（`try` 不保护自己的 handler）。`for_of_evaluation.cc` 把协议未拥有且不是转发的 handler 的 catch 值保留为普通值。`close_entries.cc` 在有更近的分支守卫时使用它。`expression_forest.cc`、`tree_flow.cc` 穿过 close 事件内的拷贝取值和比较字面量（`SameLiteral` 移到 `tree_checks.h` 共用）。`tree_edge_flow.cc` 中全部被消费的 throw bundle 视为已覆盖。
- 回退分析：过程中“用户 catch 值”的初版把作用域清理用的转发 handler 也算了进去，导致 `for (const v of x) { a(() => v); }` 失败，全量度量前已修正。`isa_recovery_variants_test` 的 `iterator-return-default` 原先记录为拒绝，现在能输出并通过 Node 对照，已更新 manifest。
- 证据：新增 fixture `try_open_decisions`（默认与 -O0，各 144 个用例，修复前拒绝）和 `for_of_close_payloads`（默认与 -O0，各 336 个用例），变异全部捕获。big.abc 11,912 → 11,954（+42），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：`CallPlanError` 4（577 条）的主因是实参内选择的结果被多次使用（`o.m((c ? a : b) ?? 1)`、`o.m((c ? a : b)?.size)`）。

## big.abc：语句式决策分支上带 phi 拷贝（`TreeObligation` 2 / `kDecisionEdgeCopies`）（2026-11-10，cc）

- 现象：短路条件的谓词要拆成语句（`$condition = ...`）时，分支边上不允许有 phi 拷贝。条件的 false 边是循环回边时，回边带着循环变量的拷贝，整个函数被拒绝。表达式路径早已用 `DecisionEdges` 处理同样的情况。
- 修正：`EmitStatementDecision` 用 `DecisionEdges` 把每条边的拷贝放进谓词的条件表达式，只在对应路径上执行；有拷贝的决策不再由 arm 重复写入。`tree_flow.cc` 的 `StatementDecision` 同步校验这个形状。
- 证据：新增 `isa_statement_decision_copies_source_test`（手工构造字节码，dynamic1206 与 dynamic2400，当前 es2abc 不生成该布局）。修复前的二进制拒绝、修复后输出，Node 差分 324 个用例，3 个变异全部捕获。big.abc 11,898 → 11,912（+14），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。

## big.abc：`&&` 右侧的 `||` 末臂是计算表达式的条件（`TreeObligation` 3 / `kPrefixArms`）（2026-11-10，cc）

- 现象：`if (x || (a && (y || t.f < a)))` 这类条件，内层选择的一臂是保留值（谓词自身的快照），另一臂是计算表达式。`logical_regions.cc` 要求另一臂也是快照或子选择，否则只接受字面量证明，于是该选择没有形成区域，留下无法归属的分支。
- 修正：字面量证明只保留给“未满足的成员引用实参”这一原有场景。值只被语句条件读取一次时，`operand()` 已证明两臂封闭，由后续的区间、树和流检查负责其余约束。
- 证据：新增 fixture `nested_conditions`（默认构建，4 个函数，Node 差分 2048 个用例，比较结果和属性读取顺序，3 个变异全部捕获；-O0 产物走另一种布局，仍被拒绝）。big.abc 11,893 → 11,898（+5），零回退；321 处文本变化，其中 275 处只是临时名编号不同，46 处是等价改写（`if` 合并为逻辑表达式、临时赋值并入条件）。cohort 零回退，3 个文件只有编号变化。ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：`TreeObligation` 3（91 条）。

## big.abc：带实例字段或返回方法字面量的 class 自引用（`InternalValueReason` 6）（2026-11-10，cc）

- 现象：静态字段读类自身时，自引用证明要求 class 创建之后、static initializer 之前没有其他闭包或调用。带实例字段的 class 在这段区间里有一次 `definemethod instance_initializer` 和一次写入 lexical 槽，因此被拒绝。成员方法内的对象字面量带方法时，证明用的 `ReadObjectBuffer` 只接受纯数据字面量，也被拒绝。
- 修正：`class_self_initialization.cc` 把当前 class 的实例 initializer 创建计入已覆盖的子站点，并按 `IsBufferMethod` 把字面量方法算作子函数（`ReadObjectBuffer` 打开 `methods`）。`class_self_scope.cc` 把实例 initializer 的创建和存储计入 corridor。
- 证据：新增 fixture `class_self_members`（默认与 -O0，Node 差分通过，4 个变异全部捕获）。big.abc 11,889 → 11,893（+4），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。实例字段这部分单独测量时 big.abc 净增 0，这些记录还有其他失败原因。
- 剩余：同一模块里有多个自引用 class（`ClassInitializerError` 1，29 条，`Self` 只有一个槽位）；成员方法里嵌套 class；实例字段读类自身（`a = C.A`）。`CallPlanError` 4（570 条）集中在 phased 函数：`o.m(g(x?.y))`、`o.m(x?.y || a)`、`o.m?.(x)`、`o.m(i++)`。

## big.abc：`try` 内的 `for…of` 带 `break`/`return`（`CompletionPortError` 4、`HoleProtocolError` 1）（2026-11-10，cc）

- 现象：`break`/`return` 内联 close 把状态写到与被测寄存器不同的寄存器（`ldtrue; sta v5`，而测试读 `v4`），端口激活要求两者相同。该内联 close 的最后一条跳转落在外层受保护区间之外，整个 close 被当成用户 `try`。catch 只转发异常（`return e`、`a(e)`）时不读属性，不会触发 refined 重试，Hole 留在 catch 值的域里。
- 修正：`completion_ports.cc` 不再要求写入槽等于被测槽，`State()` 已证明该写入。`close_boundary.cc` 允许 close 的结束位置正好落在区间末尾，前提是这条指令不可能抛出。`phased_method.cc` 在 catch 值的域含 Hole 时走与属性读失败相同的 refined 重试。
- 证据：fixture `try_for_of_spills` 增加 3 个函数（共 8 个，默认与 -O0 各 360 个用例）。`exception_throw_domain_source_test` 原先断言默认构建被拒绝，现在 16 个输出全部走行为对照（236 个用例，12 个变异）。big.abc 11,875 → 11,889（+14），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：`CallPlanError` 4（570 条）、`TreeObligation` 3（96 条）、`InternalValueReason` 6（95 条）、`CompletionPortError` 7（78 条）、2（73 条）。

## big.abc：`try` 内的 `for…of`，catch 或之后读取外部变量（`ExceptionInputError` 1、`CompletionPortError` 2、7）（2026-11-10，cc）

- 现象：`for…of` 在 `try` 内、且 handler 或 `try` 之后读外部变量时，编译器在每条指令前后写溢出拷贝（`mov v1, v0`）。原有证明把这些拷贝看成协议私有状态外泄；模块读取与 hole 守卫之间夹了拷贝后不再匹配成守卫对，模块值被当成内部值进入 catch；catch phi 的输入全是同一个值的拷贝，却仍要在 `for…of` 协议事件上分段赋值，而协议事件在树里没有位置。
- 修正：close 边界改为按控制流跟踪污点，只有非寄存器拷贝的写入产生污点，拷贝传递污点，覆盖写入清除污点（`close_boundary.cc`）。守卫对允许中间夹寄存器拷贝，只有持有该读取值的拷贝才要求不被 handler 观察（`exception_modules.cc`、`hole_guard.h`），staged 来源比较穿过拷贝（`module_phase_order.cc`）。`SourcePhiAlias` 放开 catch 阶段：输入恒等的 catch phi 直接读根值，不分配 slot、不分段（`evaluation_aliases.cc`、`exception_copies.*`）；同一 bundle 里 identity 与普通拷贝混合时，`expressions` 只保存实际分段的拷贝（`tree_edge_flow.cc`、`tree_operands.cc`）。close 守卫在没有 `done = true` 写入时，允许被测寄存器此后用来溢出无关的值（`close_entries.cc`）。staged 拷贝的来源是协议事件内的拷贝时，取它搬运的值（`expression_copies.cc`）。
- 回退分析：`big86`/`big87` 出现 2 条 `TreeObligation` 10，是混合 bundle 的 `expressions` 留空造成的实现缺陷，已修复。`exception_throw_domain_source_test` 的默认构建从 `CloseEntryError` 推进到后面的 `CompletionPortError` 4，仍以带类型的方式拒绝，已更新期望值。`exception_copies_test` 的图只有单一输入，现在属于恒等 phi，测试改用更窄的 phi 域以继续覆盖分段机制。
- 证据：新增 fixture `try_for_of_spills`（默认与 -O0，5 个函数），Node 差分 225 个用例（迭代器 next/return/结果对象故障、循环体抛出），4 个变异全部捕获。big.abc 11,828 → 11,875（+47），另有 6 条部分输出（status 4）转为完整输出；零回退，7 处文本变化全部只是临时名编号不同；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：`CompletionPortError` 4（99 条）、7（71 条）、2（53 条）；`TreeFlowError` 1（47 条，变量在 `for…of` 循环内改写且 catch 读取，协议事件上需要分段赋值）。

## big.abc：async 函数里含 `await` 的 `for…of`（`AwaitRegionError` 1、`kTryBoundary`、`ExpressionError` 3、`kResolveSuccessor`）（2026-11-10，cc）

- 现象：`for…of` 循环体内有 `await` 时，编译器在每条指令前后重复写溢出拷贝（`mov v8, v0` 等），并生成长度为 0 的 try 区域。await 协议无法匹配固定的指令序列；`asyncfunctionresolve` 与 `return` 之间也夹着这些拷贝；close 所读的迭代器相关 phi 被分段成普通异常拷贝，而其来源值已被协议消费，没有绑定。
- 修正：`ProveAsyncCompletion` 串联三个归一化：`DropEmptyTries` 去掉零长度 try 及其不可达 handler；`RemoveAwaitSpills` 去掉 await 协议内部重复写入、且期间未改写的拷贝；`RemoveResolveSpills` 去掉 resolve 到 return 之间无跳入的纯拷贝（其后没有可抛出或读取寄存器的指令）。`evaluation_plan` 与 `evaluation_verify` 对存在 `for…of` close 区域的函数统一使用 `kForOfClose` 投影，协议 phi 不再分段。
- 证据：新增 fixture `async_for_of_await`（默认与 -O0，8 个函数），Node 差分 864 个用例（迭代器 next/return/结果对象故障、await 的 resolve/reject/同步抛出），3 个变异全部捕获。big.abc 11,805 → 11,828（+23，另有 2 条从失败变为部分输出），零回退、零文本变化；cohort 零回退、零变化；ctest 仅两个已知失败（`file_generator_return_source_test`、`file_generator_return_loop_source_test`）。
- 剩余：async 中循环体只有 `return`、`try` 包裹含 `await` 的 `for…of`、嵌套 `for…of`（`CompletionPortError` 7）；循环体内 try/catch（`TreeObligation` 10）；循环体闭包加 `await`（`TreeFlowError` 6）。

## big.abc：async 函数把 Promise 寄存器当临时寄存器复用（`AsyncCompletionCheck` 17、28）（2026-11-09，cc）

- 现象：优化后的 async 函数把 Promise 存到别的寄存器（`mov v1, v0`），`v0` 另作他用，之后再 `mov v0, v1` 放回。原有归一化要求 Promise 寄存器及其拷贝只放 Promise，有任何其他用途就整体放弃。
- 修正：`NormalizePromiseRegisters` 改为按读取判断。逐条指令计算“必定持有 Promise”和“可能持有”。选一个只放 Promise 的拷贝作基准（Promise 寄存器合格时就是它自己），必定持有时的读取改写到基准，持有 Promise 的拷贝移除，其他时刻的普通用途保持不动。只在部分路径上持有的读取、调用窗口里含 Promise 的情况拒绝。所有候选都合格时走原路径，已通过的输出不受影响。
- 证据：`async_promise_copies` 新增手工构造的 `reused` 用例（dynamic1206 与 dynamic2400，旧二进制拒绝，源码层面 es2abc 难以稳定触发）；输出与源码逐句一致，Node 差分 13 个用例，4 个变异全部捕获。big.abc 11,789 → 11,805（+16），零回退、零文本变化，`kPromiseIdentity` 58 → 14、`kPromiseUse` 81 → 13；cohort 不变；`ctest` 只剩两个已知 generator 失败。
- 剩余：`AwaitRegionError` 1（80 条，`for…of` 循环体内的 `await`）；`kTryBoundary`（56 条，长度为 0 的 try 区域）。

## big.abc：普通函数里证明不了的默认值留在函数体（`FunctionAbiError` 7、`DefaultBodyError` 2）（2026-11-09，cc）

- 本地可复现：`constructor(x = 0, y = 0)`、`f(a, b = 0, c = 0)`。es2abc 把相同常量提到第一个测试之前（`ldai 0; sta v0`），各默认值证明都认不出这种形状，函数因 `length` 不符或证明失败被拒。
- 修正：和 phased 路线同样的办法。所有证明都未命中时，测试和赋值留在函数体，签名只把第一个默认形参写成 `= void 0` 以保持 `length`（`DefaultBody::BuildLengthMarker`）。rest 形参和 generator 不走这条路。
- 回退分析：第一版使 cohort 回退 16 条（`DerivedProjectionError` 14），都是没有默认值、只是 `length` 小于形参数的隐式转发构造器，判定不合理。修正为函数体确实把该形参和 `undefined` 比较时才加标记。代价是 big.abc 少修 13 条（形参不直接参与比较的形状），后续单独处理。
- 语义说明：`f(a, b = c, c = 1)` 的默认值读取后面的形参。规范要求抛 `ReferenceError`，但 es2abc 的字节码直接读寄存器，没有 TDZ 检查，方舟上 `f()` 得到 `[undefined, undefined, 1]`。输出保持字节码行为，不写成会引入 TDZ 的原生语法；`parameter_expressions` 的 `later` 用例由断言拒绝改为断言该行为。
- 证据：新 fixture `tests/fixtures/isa/retained_parameter_defaults`（默认与 `-O0`，旧二进制拒绝）；Node 差分 338 个用例，覆盖 `length`、缺省 / `undefined` / `null` / 假值实参、捕获形参、派生构造器；4 个变异全部捕获。big.abc 11,753 → 11,789（+36），零回退、零文本变化；cohort 不变；`ctest` 只剩两个已知 generator 失败。

## big.abc：spread 已初始化的捕获变量（`ArrayInitializationError` 11）（2026-11-09，cc）

- 本地可复现：`let T = b; const g = () => T; return [1, ...T];`、`o.m(...T)`。被捕获绑定的读取后面跟一条已证明满足的 TDZ 检查，这条检查被算成该读取的第二个使用者。模块变量的读取早已和它的检查配对，词法绑定没有。
- 修正：`Operands` 把已证明初始化的 cell 检查登记到 `plan.guards`，和模块读取共用同一套配对与事件顺序。
- 证据：新 fixture `tests/fixtures/isa/captured_spread_operands`（默认与 `-O0`，旧二进制拒绝）；Node 差分 380 个用例，覆盖迭代器打开和 `next` 的顺序、闭包在 spread 前改变绑定、不可迭代值和抛出；3 个变异全部捕获。big.abc 11,711 → 11,753（+42），零回退、零文本变化；cohort 不变；`ctest` 只剩两个已知 generator 失败。
- 剩余：`new C(...T)`（`CallPlanError` 9，`new o(a, ...b)` 同因）；捕获的 rest 参数（`RestOwnershipError` 2）。

## big.abc：try / async 中作为成员调用实参的 `||` / `&&` 链（`CallPlanError` 4）（2026-11-09，cc）

- 本地可复现：`try { o.m(a.b || a.c || a.d) } catch …`、`await 0; o.m(a?.b ? c : 1)`。链式选择里内层的值既被外层测试读取（中间隔一条寄存器拷贝），又保留在外层的边上，phased 选择路线因此不认领内层，走到内层的分支就停下（`kPrefixEvent @kRoot`）。
- 修正：内层选择成为外层测试的操作数，外层路线走到内层时跳到内层的汇合点；内层的前缀和拷贝归内层所有；`TreeFlow` 接受外层保留边上融合的内层表达式。
- 取舍：`-O0` 下保留边还有一条 `lda` 拷贝，内层表达式会被引用两次，仍拒绝，fixture 暂只含默认编译。
- 排查记录：`scratchpad/bat.py` 曾向固定目录输出，而 `abc_structure` 拒绝写入已存在目录，重跑读到的是旧结果，一度误判修复无效；已改为临时目录。
- 文本变化：big.abc 39 条，8 条仅编号不同，其余是分步赋值合成表达式；变化文件语法检查零失败，未赋值临时变量数不变。
- 剩余：`o.m(a?.b || c)`、`o.m(a?.b ?? c)`（`??` 形式）、`o.m?.(a)`、`o.m(g(a ? 1 : 2))`。
- 证据：新 fixture `tests/fixtures/isa/phased_chained_selections`（默认编译，旧二进制拒绝）；Node 差分 1,850 个用例，4 个变异全部捕获。big.abc 11,703 → 11,711（+8），零回退；cohort 不变；`ctest` 只剩两个已知 generator 失败。

## big.abc：`for…of` 直接嵌套在 `for…of` 内（`CompletionPortError` 2）（2026-11-09，cc）

- 本地可复现：`for (const x of xs) { for (const y of x.ys) { g(y); } }`。es2abc 在内层 close 的异常路径上把外层迭代器和完成标志恢复到 `v4` / `v5`（`mov v9, v2; mov v11, v0; mov v4, v11; mov v5, v9`），外层 handler 再读这两个寄存器。
- 修正（都是把“内层 close 只是在传递外层状态”这一事实告诉各层检查）：
  - `close_boundary`：读取方是任一已认证 close 的成员时，不算私有状态泄露。两边都会被原生 `for…of` 取代，读到的值由外层自己的迭代器引用证明检查。
  - `for_of_identity` / `for_of_evaluation`：close 里的纯寄存器拷贝可以传递另一协议的迭代器值，值的归属不变，后续使用继续检查；同时属于转发和 close 的操作以 close 为准。
  - `tree_flow`：内层迭代完成的边直接跳回外层循环头时，这条 `continue` 形态的传递也算迭代完成端口。
  - `tree_correspondence_origins`：一条物理跳转可同时是内层出口和外层继续，边来源允许被两个控制节点引用。
  - `function_tree`：被标给内层协议、而内层循环尚未生成的死传递操作，留给末尾的统一补记。
- 剩余：内层或外层有 `break` / `return` 的嵌套形状（`CloseEntryError` 3）；`try` 内的 `for…of`（`CompletionPortError` 2）；内外层变量同时被闭包捕获（`TreeFlowError` 6）。
- 证据：新 fixture `tests/fixtures/isa/nested_for_of`（默认与 `-O0`，默认编译旧二进制拒绝）；Node 差分 2,592 个用例，逐个记录两层迭代器的打开、`next`、`done` / `value` 读取、`return` 顺序，并组合 open/next/return 抛出和循环体抛出；4 个变异全部捕获。big.abc 11,686 → 11,703（+17），零回退、零文本变化；cohort 不变；`ctest` 只剩两个已知 generator 失败。

## big.abc：条件中嵌套选择的操作数已有值（`kPrefixArms`、`TreeFlowError` 5）（2026-11-09，cc）

- 本地可复现：`if (a && (b.q || c))`、`if (a.p && (b || c))`（`TreeObligation` 3，`DecisionPrefixError::kPrefixArms`）；`-O0` 的 `if ((a > b && (b > c || d)) || a < c)`（`TreeFlowError::kSnapshot`）。
- 原因与修正：
  - 内层选择的一臂是已有的值，没有自己的求值块。选择发现只在结果是成员调用实参时才接受这种“裸臂”，放到条件前缀里就没有归属。现在结果由分支（含其 `isfalse` / `istrue` 转换）唯一读取时也接受；两处相同判断合并为 `expression_owned`。
  - 比较结果本身是布尔值时，`ToBoolean` 把来源合并到了保存比较结果的赋值上。`TreeFlow` 的两处来源比较和来源对应校验只认严格相等，现在识别这种合并来源。
- 回退分析：第一版有 1 条回退（`Image.visibility(!a.h && a.g() && !a.l() ? V : H)`）。实参内部的选择被新规则认领，打乱了调用原有的路线，判定不合理。修正为：判断落在成员调用的 callee 读取与调用之间时保持原规则。修正后零回退。
- 文本变化：big.abc 已成功记录中 327 条文本变化，99 条仅临时变量编号不同，其余是同一机制把 `$phi` 分步赋值合成条件表达式，例如 `if (!a || !b || !c)`、`return !(x || y)`。按类抽样审查语义等价；全部变化文件通过语法检查（`.ets` 的 `import lazy` 按普通 import 处理后），未赋值临时变量数不变（56）。cohort 有 7 条同类文本变化。
- 证据：新 fixture `tests/fixtures/isa/decision_snapshot_arms`（默认与 `-O0`，旧二进制拒绝）；Node 差分 3,027 个用例；4 个变异中 3 个捕获，未捕获的 `b || c` → `c || b` 两侧均为普通值，只看真假，属等价变异。big.abc 11,615 → 11,686（+71），零回退；`ctest` 只剩两个已知 generator 失败。

## 诊断：phased 选择路线的拒绝原因写入 manifest（2026-11-09，cc）

- 背景：`call_reference` 只能说明 callee 没有内联，phased 选择路线里真正拒绝的检查项看不到。
- 做法：`OperandSelections` 在 `BuildPhaseSelectionOperands` 时按消费者记录第一个拒绝点（`CallRouteGate`、卡住的操作及其放置），经 `CallPlan` 写入 `call_reference.route`。复验路径不记录，任何放置判断都不读取它。
- 证据：big.abc 相对上一版零回退、零文本变化；cohort 不变。515 条调用失败中，393 条没有进入该路线（普通流，或选择不是直接实参），72 条卡在前置实参里的根事件（`kPrefixEvent @kRoot`），16 条 `kScope`。

## big.abc：try 内成员调用实参读取已初始化的词法绑定（`CallPlanError` 4）（2026-11-09，cc）

- 本地可复现：`Object.defineProperty(T.prototype, k, dec(T.prototype, k, d) || d)`、`o.p(T.q, a ? 1 : 2)`，其中 `T` 是模块里被闭包捕获的 `let` / 类。phased 选择路线的 `Prefix` 只放行 `kModuleGuard`，而词法绑定的初始化检查是 `kCellGuard`，所以模块变量能过、词法绑定被拒。
- 修正：`Prefix` 同样放行 `kCellGuard`。这种检查已证明绑定完成初始化，不会抛出，也不产生独立事件。
- 排查记录：曾尝试把未证明初始化的外层绑定读取（`kGuardedCellRead`）一并认领进前置实参，结果原本经组合阶段通过的形状失败，已撤销。
- 剩余：函数内 try 中读取外层绑定的 `o.p(late.q, a ? 1 : 2)`；实参就是裸绑定的 `o.p(T, a || b)`。
- 证据：新 fixture `tests/fixtures/isa/phased_guarded_arguments`（默认与 `-O0`，旧二进制拒绝）；Node 差分 53 个用例，4 个变异全部捕获。big.abc 11,598 → 11,615（+17），零回退、零文本变化；cohort 不变；`ctest` 只剩两个已知 generator 失败。

## big.abc：try / async 函数中的表达式默认值（`PhasedParameterError` 3）（2026-11-09，cc）

- 本地可复现：`function encode(m, w = Writer.create()) { try { … } catch … }`、`async function f(a, b = g()) { … }`。phased 默认值证书只接受字面量，任何带调用、属性读取、对象字面量或闭包的默认值整个函数都被拒绝。big.abc 中 148 条，其中约 100 条是 protobuf 生成的 `encode`。
- 修正：不把初始化器搬进签名，默认值测试和赋值按字节码原样留在函数体，签名只写 `= void 0` 以保持函数 `length`：
  - 前缀中已证明的字面量默认值仍是原生形式；从第一个证明不了的默认值起，它和其后的默认值都留在函数体；
  - 一个默认值也搬不了时，把位于 `length` 处的形参标记为 `= void 0`（证书字段 `length_marker`）；
  - 没有新的语义证明：函数体就是原字节码，`undefined` 与缺省本来走同一分支，异常也沿原路径（调用方，或 async 的 reject）；
  - generator 仍拒绝：默认值在调用时求值，放进函数体会推迟到第一次 `next()`。
- 取舍：输出是 `function f(a, w = void 0) { if (w !== void 0) … else … }`，语义准确，但不如原生 `w = Writer.create()` 易读。原生形式需要 phased 路线补齐签名内的捕获、模块读取和异常端口，尚未做。
- 本次发现、未修：try 内 `[a, W]` 这类数组元素读取带 TDZ 检查的外层绑定（`EvaluationError` 5）；默认值之后跟 rest（`f(a, b = g(), ...r)`，`SyntaxResolutionError` 1）；try 内的派生构造器（`DerivedProjectionError` 11）。
- 证据：新 fixture `tests/fixtures/isa/phased_expression_defaults`（默认与 `-O0`，旧二进制拒绝）；Node 差分 209 个用例，覆盖 `length`、缺省/`undefined`/`null`/`0` 实参、求值顺序、初始化器抛出（try 外、async reject）、捕获形参、方法与构造器；4 个变异全部捕获。`phased_defaults` 中原先断言拒绝的 `effectful` 改为断言成功。big.abc 11,475 → 11,598（+123），零回退、零文本变化；该组 148 条中其余 25 条已转为其他原因。

## big.abc：含用户 try 的模块中，读取自身的类静态字段（`InternalValueReason` 6）（2026-11-09，cc）

- 本地可复现：模块里有一个用户 `try`（big.abc 中多为每个模块的 `_qf_` 热重载 try）时，模块入口按 phased 读取；`export class A { static y = A.name; }` 的静态初始化器读取类私有环境里的自身，封闭读取被拒，且类内绑定这条路线只为普通创建者实现。
- 修正：class-self 证明链（`ClassSelfInitializationInput` 及 proof/scope/draft/enclosure）改为基于 `ClassCreator`，同一套证明同时服务普通与 phased 创建者，phased 只在确实不同的地方分支：
  - phased 保留寄存器副本：callee、receiver、类值与 store 操作数都按副本根比较，未被读取的 `sta`（如未使用的 `prototype`）不算观察；
  - phased 没有分离出的清理投影，类的 cleanup try 作为普通控制保留，异常沿它走，不再要求直达函数出口；
  - phased 创建者传递已初始化的模块槽，初始化器可读取 import；
  - `FindClassPrototypeReads` 支持 phased 图。
  - 顺带把普通与 phased 的“封闭读取失败后尝试草案”收敛到同一个 `ConsumeClassSelf`。
- 取舍：初始化器读取外层局部变量（`kOuter`）的 phased 情况仍拒绝，尚未建立 phased 的捕获绑定。
- 排查记录：`try { f = 1 } catch { f = -1 }` 输出中 `f = $value3` 看起来像丢值，实际 `try` 体不可抛出，catch 是不可达死代码，语义正确，未改动。
- 剩余：同组 98 条，主因是 `kScope` 58、`kGuard` 16、`kWrite` 10、`kOrder` 10；一个模块里两个都读自身的类（`ClassInitializerError` 1，普通流也拒绝）；函数内部 try 中的类（`CaptureEvaluationError` 1，普通流也拒绝）；async 函数内的类。
- 证据：新 fixture `tests/fixtures/isa/phased_class_self`（默认与 `-O0`，旧二进制拒绝）；Node 差分通过；4 个变异全部捕获。big.abc 11,326 → 11,475（+149），零回退、零文本变化；cohort `csr171/def` 与 `csr170/def` 零回退、零文本变化；ctest（`build/regression`）只有两个已知失败。

## big.abc：同一成员调用实参内的多个条件（`CallReferenceError` / `kCrossRegionValue`）（2026-11-09，cc）

- 本地可复现：`o.m(a?.p + b?.q)`、`o.m('s' + (a?.p ?? 'x') + 't' + (c ?? 'y'))`、`o.m(a.l?.p || a.r?.q)`。普通流以前只把直接作为实参的选择纳入成员引用路线；
  选择落在实参表达式内部（二元运算的左操作数、跨后续选择保存的中间值、`||` 的右臂是另一个选择）时找不到消费者，`o.m` 的读取只能留作跨区临时值。
- 修正（都是对已有路线的扩展，没有新增并行机制）：
  - `ReferenceArguments` 记录每个操作属于哪个成员调用的实参树，并沿 `kCrossRegionValue` 的唯一使用继续传播；
  - `IndexSelections` 对实参树内任意位置的跨块使用都给出 reference-only 消费者，前提是该选择在对应 callee 读取之后求值；选择在读取之前完成的，不进入路线；
  - `FindJointSelectionUses` 沿跨区保存的中间值继续向上找所属调用；
  - 条件表达式的臂是嵌套选择时，复用其自身的区域证明，不再要求字面量证明。
- 取舍：试过“按嵌套层反复重建区域”和“臂头允许常量”，可再多 4 个记录，但 `o.m(a ? n.q(b ? 1 : 2) : 3)` 仍在后续的树流检查失败，未纳入。
- 既有测试调整：`joint_selection` 的 `booleanNormalized-O0` 和 `logical_reference_routes` 的 `retained.abc` 以前断言拒绝，现在能发布且文本与源码一致，改为正向差分（后者新增 126 个场景）。
- 剩余：`a?.p ?? b?.q ?? 'z'`（默认优化）；条件臂里的成员调用或对象字面量（`o.m(a ? n.q(b ? 1 : 2) : 3)`、`o.m(a ? 0 : {x: b ? 1 : 2})`）；phased 流的 `o.m?.(a)`、`o.m(a?.b || c)`、`o.m(g(a) ?? c)`；后缀更新实参 `o.m(x++)`。
- 证据：新 fixture `tests/fixtures/isa/argument_selection_trees`（默认与 `-O0`）；Node 差分 394 个 case；5 个变异全部捕获。big.abc 11,299 → 11,326，零回退、零文本变化；cohort `csr170/def` 与 `csr166/def` 零回退、零文本变化；ctest（`build/regression`）只有两个已知失败。

## big.abc：try/async 中成员调用实参的 `a ?? b`（回退值已可用，`CallReferenceError` / `kCrossRegionValue`）（2026-11-09，cc）

- 本地可复现：`try { return o.m(a ?? b); } catch …` 与 `async function f(o, a, b) { return o.m(a ?? b); }`。回退值是已有寄存器时，es2abc 在两条
  nullish 路径上各放一条 `mov`，join 有三个输入、没有共享块；其中一条分支边直接进入 join，不拥有任何块。phased 嵌套选择只按“块路径”找臂，
  找不到这条边，外层选择无法闭合，`o.m` 的读取只能留作跨区临时值。
- 修正：`NestedPhaseSelections` 把携带已可用值的裸分支边当作叶子。准入与普通流相同：只有被选值恰好完成一个未满足的成员引用实参、且唯一使用
  由该表达式拥有时才成立。第一版不加此限制，big.abc 多 5 个记录，但 1 个回退、140 个已成功记录文本改变，未采用。
- 剩余：phased 流的 `o.m?.(a)`（读取是 root 临时值而不是 predicate snapshot，且 phased 每个操作自成一块，同块快照逻辑不能直接复用）。
  该组 542 个记录中约 320 个位于 try/async 函数。
- 证据：新 fixture `tests/fixtures/isa/phased_nullish_fallbacks`（默认与 `-O0`，默认优化级别旧二进制拒绝）；Node 差分 149 个 case；4 个变异全部捕获。
  big.abc 11,295 → 11,299，零回退、零文本变化；cohort 零回退、零文本变化；ctest（`build/regression`）只有两个已知失败。

## big.abc：成员调用实参中嵌套在被测操作数内的 `??`（`CallReferenceError` / `kCrossRegionValue`）（2026-11-09，cc）

- 本地可复现：`m.set(o[c ?? ''] ?? 'r')`、`m.set(o[c?.k ?? ''] ?? 'r')`。外层 `??` 的被测值 `o[…]` 被两个测试和 keep 边共同使用，
  不是单一消费者，于是内层选择既进不了成员调用的实参集合（裸臂的条件表达式被拒），也进不了引用路线；`o.set` 的读取
  只能留作跨区临时值。
- 修正（均只是发现/路线，区间证明与独立校验不变）：
  - `ReferenceArguments`：多用途根值经 keep 边流入“唯一用途是实参”的 phi 时，算作该实参的一部分（每个 phi 最多看两个 use）。
  - `ReferenceRouteIndex`：这样的值把路线接到所在选择的消费者上，内外两个选择进入同一条引用路线。
  - `FindJointSelectionUses`：同样穿过被测并保留的操作结果，覆盖内层是 `?.` 的形状；发布仍只限 phi。
- 剩余：手写括号的 `(x?.a)?.b` 作为实参、提升常量的 `(c ?? 1) ?? 'r'`。该组（547 个记录）绝大部分不是本形状，本次仅净增 4 个。
- 证据：新 fixture `tests/fixtures/isa/nested_nullish_arguments`（默认与 `-O0`，旧二进制拒绝）；Node 差分 59 个 case（接收者、callee
  先读、getter 次序、各层 null/undefined/假值）；5 个变异全部捕获。big.abc 11,291 → 11,295，零回退、零文本变化；cohort 零回退、零文本
  变化；ctest（`build/regression`）只有两个已知失败。

## big.abc：`= {}` / `= []` 默认值，以及 try/async 函数中读取外层环境的字面量默认值（2026-11-05，cc）

- 本地可复现：
  - `function f(a, o = {})`（非 phased）：表达式默认值证明不接受对象/数组分配（`DefaultBodyError::kProof`，
    `ParameterExpressionError::kExpression`）。
  - `function f(a, o = {}) { try { … } catch … }` 与 async 方法中的同样写法：phased 默认值证书只接受纯字面量
    （`PhasedParameterError::kInitializer`）。
  - `function put(a, b = false) { try { if (p) … } … }`，函数体随后读取外层闭包变量或类绑定：phased 默认值证明在
    最后一个默认值之后继续扫描，遇到不属于序言的 cell 访问时直接拒绝（`PhasedParameterError::kCapture`），
    而不是把它当作函数体的开始。
- 修正：
  - phased 序言扫描遇到非序言分配的 cell（外层环境或之后分配的 cell）的 load/store 时结束序言，不再拒绝。
  - 表达式默认值语法接受无缓冲区的 `createemptyobject` / `createemptyarray`（`EmptyObjectExpr` / `EmptyArrayExpr`），
    证明、树构建与树校验三处同步。
  - phased 证书的初始化值增加 `PhasedEmptyObject` / `PhasedEmptyArray`：
    - 每次分配是不同的 atom（不与其他分配视为同值）；只允许出现在缺省分支，且结果只流入合并 phi。
    - 签名生成 `{}` / `[]`；结构、ABI 与打印的签名准入同步接受这两种节点（仅在 phased 证书拥有签名时）。
    - 残余图中缺省分支不可达，原分配的异常出口只存在于原图；输入校验只允许跳过被移入签名的初始化操作的出口。
    - 恢复流校验允许分配初始化值多一条抛向调用者的边（资源耗尽），其余边形不变。
- 剩余：phased 函数的非空表达式默认值（`= Math.PI`、`= g()`、`= m.X`、函数字面量）仍为 `PhasedParameterError::kInitializer`
  （big.abc 148 个记录，其中部分原先报 `kCapture`）；phased 残余图把缺省分支变成不可达，表达式需要独立于残余图的证明路线。
  非 phased 路线上，表达式默认值之后跟随提升到寄存器的字面量（`f(a, s = a.x, d = 0)`）仍为
  `ParameterExpressionError::kScope`；函数字面量默认值（`= () => …`）仍不在表达式语法内。
- 证据：新 fixture `tests/fixtures/isa/{try_default_captures,empty_literal_defaults,phased_empty_defaults}`（默认与 `-O0`，
  旧二进制均拒绝）；Node 差分分别 47/17/26 个 case，含 `length`、缺省/undefined/null/实参、每次调用新建对象；
  变异全部捕获（`{}`↔`[]`、`{}`→`null`、改字面量值、去掉默认值）。big.abc 11,245 → 11,291，零回退、零文本变化；
  cohort（`harmony-exploration-2026-10-12`）零回退、零文本变化。

## big.abc：只剩死比较的 `x = undefined` 默认值（`FunctionAbiError::kLength`）（2026-11-05，cc）

- 本地可复现：`function g(a, x = undefined) { return a; }`（默认优化级别；形参未被使用）。es2abc 删除了分支，只留下
  结果未用的 `ldundefined; stricteq a4`，签名因此没有默认值，`length`（1）与形参数不符。
- 修正：新增 `DefaultBody::BuildDeadUndefined`（`DeadDefaultProof`）。
  - 条件：block 0 中，环境序言之后、任何 live 操作之前，有一个已移除的 `undefined === formal[length]`。
  - 签名给该形参 `= undefined`，并接管该比较的 pc（origin 改为 retained，残余图 revision 递增）；函数体不变。
  - 只在字面量、表达式与 cell 默认值都未命中时尝试；形状不符时照旧回退。
- 剩余：死比较之后又跟随带提升常量的其他默认值（`f(x = undefined, y = 2)`，`ldai 2; sta v0` 在最前），字面量候选
  查找仍要求第一个候选恰好是 `length` 号形参。
- 证据：新 fixture `tests/fixtures/isa/undefined_defaults`（第二个形参、唯一形参、捕获 this 的方法；默认与 `-O0`，旧
  二进制默认级别失败），比对 `length` 与省略、undefined、null、显式实参的结果；2 个变异全部检出。big.abc 11,231 →
  **11,245**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：捕获 this 的方法中的 super 成员（`TreeStructureError::kUnsupportedSyntax`）（2026-11-04，cc）

- 本地可复现：`m(ctx) { this.v = super.m(ctx); this.ch.forEach(c => this.add(c, ctx)); }`。闭包捕获 `this` 时，es2abc
  把接收者存入私有环境槽（`lda a2; stlexvar`），之后 `ldsuperbyname` 的接收者从该槽读回。树把这次读取打印为单元符号，
  而 super 成员的 base 必须是 `this`，于是结构检查拒绝。big.abc 中该组 82 条里有 72 条含 super。
- 修正（新 `receiver_cell.h`，被 expression forest 与 tree operands 共用）：`ReceiverCellLoad` 识别方法（不含构造器：
  派生构造器会重新绑定 this）中这样一次词法读取。
  - 单元是本函数的局部单元，唯一一次存储是 receiver entry。
  - 读取值的每个 live use 都是 super 成员读取的接收者，或经该成员发起的调用的接收者。
  - 这样的读取打印为 `this`，验证器对 super 接收者同样接受它。其他用途仍是单元符号，按 binding plan 的约定
    “不把 native receiver 推广到 cell load”。
- 剩余：箭头函数内的 `super.m()`（读取被捕获的外层接收者单元）；结构检查目前只在方法与构造器中允许 super 成员。
- 证据：新 fixture `tests/fixtures/isa/super_captured_this`（super 方法调用、super getter、字面量键；默认与 `-O0`，旧二进制
  两级都失败），比对 super 调用接收者、getter 接收者、回调与改绑接收者；2 个变异全部检出。big.abc 11,197 →
  **11,231**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：phased 创建者中带环境序言的 rest 构造器（`RestOwnershipError::kOrder`）（2026-11-04，cc）

- 本地可复现：`class H extends B { constructor(...args) { super(...args); this.l = new L(() => [this, new.target]); } }`，
  模块入口另有顶层 `try`（phased）。构造器在 `copyrestargs` 之前执行 `newlexenv; stlexvar new.target; stlexvar this`。
  big.abc 中 57 条同形（多为热修复注入的 `_qf_globals` try 包装）。
- 原因：rest 所有权证明处理带副作用的前缀时，需要函数自身的 `ValueEnvironments`。`descendant_classes.cc` 为 phased
  创建者的类成员调用 `ResolveFunctionSyntax` 时只传了 cells，没有传 environments，证明于是以 `kOrder` 失败。
  `family_tree.cc` 的同一调用两者都传。
- 修正：`descendant_classes.cc` 与 `family_tree.cc` 一致，传入 phased 的 `CellEnvironments()` 或普通的
  `values.environments`。
- 证据：新 fixture `tests/fixtures/isa/phased_rest_constructor`（默认与 `-O0`，旧二进制两级都失败），比对转发参数、
  捕获的 this/new.target、子类化与顶层 try 的两种结果；2 个变异全部检出。big.abc 11,163 → **11,197**，零回退、零文本
  变化；cohort 逐字节一致。

## big.abc：带缓冲区前缀的数组字面量中的选择表达式（`kLiteralOrder`）（2026-11-04，cc）

- 本地可复现：`new Map([["liveId", o.liveId ?? ""], ["cmd", o.cmd ?? ""]])`、`["id", o.id ?? ""]`（两级都失败）。
  `createarraywithbuffer` 先放入常量前缀，后续元素由 `stownbyindex` 写入。
- 原因：staged indexed 数组的游标从 0 开始，第一个后续定义（下标 1）与之不符。staged 形式的检查也只接受空数组分配。
  缓冲区元素数只在有 spread 时才由数组初始化计划计算。
- 修正：
  - `array_initialization` 导出 `ArrayBufferCounts`，与数组初始化相同的池解码与稠密前缀检查。
  - 评估计划在存在缓冲数组时计算它（有 spread 时复用其 metadata），传入 literal plan 并记入
    `LiteralPlan::buffers`。
  - staged 游标从缓冲前缀长度开始。构建与验证都用该值，第一个后续定义的下标必须恰好等于它。没有计数时游标为 0，
    检查照旧拒绝。
- 证据：新 fixture `tests/fixtures/isa/buffered_array_selections`（单对、嵌套对、Map 条目、常量前缀后的条件；
  默认与 `-O0`，旧二进制两级都失败），每级 22 例，比对元素、getter 顺序、Map 内容，并以 `Array.prototype[1/2]` setter
  验证元素是定义；2 个变异全部检出。big.abc 11,153 → **11,163**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：数组字面量元素中的选择表达式（`LiteralError::kDefinition` / `kLiteralStagedStorage`）（2026-11-04，cc）

- 本地可复现：`return [o.a, o.id ?? ""];`（默认优化级别）。元素值在选择 join 之后才可用，数组字面量因此是 staged
  （statements）形式。数组没有对应的源码 Set 回退：`arr[1] = x` 会经过原型链，可被 `Array.prototype` 上的
  setter 观察到。验证器于是正确要求完整的聚合投影。
- 原因：`??` 与 `?:` 选择只在 `ReferenceArguments` 种下的子树里被发现，它只覆盖成员调用参数，以及作为参数的对象
  字面量字段。对象字面量的 staged 形式有赋值回退（缓冲区已有该属性），数组没有。
- 修正（`reference_arguments.h`）：staged indexed 数组字面量的元素定义也作为种子，原因相同：整个聚合必须是一个
  表达式。随后既有的 object route 把 `[a, b ?? c]` 作为整体输出。
- 带缓冲区前缀的数组见上一条。
- 证据：新 fixture `tests/fixtures/isa/array_selections`（`??`、`?:`、`||`、`&&` 元素；默认与 `-O0`，旧二进制默认级别
  失败），每级 99 例，比对元素值、getter 顺序、自有键，并安装 `Array.prototype[1]` setter 验证元素是定义而非赋值；
  2 个变异（含改写为下标赋值）全部检出。big.abc 11,150 → **11,153**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：finally 内 try 的延迟赋值回到其所属分支（`ExceptionControlError::kMultipleExits`）（2026-11-04，cc）

- 本地可复现：`let r = 1; try { r = a(); } catch (e) { c(e); } finally { if (r > 0) b(); } return r;`；finally 中再嵌
  try 的形状（`fd = open(); ok = true; ... finally { if (fd > -1) try { ... } catch {} }`）同样失败。
- 原因：es2abc 把受保护赋值的寄存器 move 推迟到 try 范围之后（`try_end: jmp L; ... L: mov r, tmp`）。拓扑里的
  `Forwarders` 本来就把只由受保护分支正常出口到达的纯 move 并回该分支，但有三处不足：
  - 被提升到“原 owner 之下的子作用域”，即最外层。在 finally 包装内，于是落到包装 try 而非内层 try，内层 try
    出现两个出口延续。
  - 识别 transport 时，从 copy 走到 phi 边的路径不接受 copy 自身的 Commit 阶段，也不接受连续多条 move。
  - catch 分支的出口若是 `mov ...; jmp`，前一次的截断只接受跳转，范围仍越界。
- 修正：
  - `exception_topology.cc`：纯 corridor 继承进入它的分支的确切（最内层）作用域，只要原 owner 是该作用域的
    祖先。多个分支进入时取最近公共作用域，不高于原 owner；单层 try 与 finally 哨兵的结果与原来相同。
  - transport 路径接受 copy 自身的 Commit，以及纯 copy 与 jump-only 块组成的链。
  - `exception_regions.cc`：推断 handler 的截断也接受无副作用、不会抛出的 move。
  - 两处既有输出变化（`RpcInterceptorManager`、`NFClandingPerfMonitor`）只是把 `$phi = $hole` 哨兵赋值从内层
    try/catch 之后移到内层 try 体末尾：赋值不会抛出，try 抛出时两者都跳过，语义相同。
- 证据：新 fixture `tests/fixtures/isa/finally_deferred`（finally 读延迟赋值、空 catch、finally 内 try；默认与
  `-O0`，旧二进制默认级别失败），每级 32 例，比对赋值结果、catch/finally 副作用与逃逸异常；2 个变异全部检出。big.abc
  11,117 → **11,150**，零回退；仅上述两处已审阅的文本变化；cohort 逐字节一致。

## big.abc：推断 handler 范围不越过外层受保护范围末尾的出口跳转（`CatchRegionError::kCrossingScopes`）（2026-11-04，cc）

- 本地可复现：`for (const l of xs) { try { l.on(ev); } catch (e) { log(e); } }`（默认优化级别）；带 catch 的 finally
  （`let r = 1; try { r = a(); } catch (e) { c(e); } finally { if (r > 0) b(); }`）同样触发。
- 原因：内层 catch 的 code_size 为 0，其范围由“只经 catch 入口可达的代码”推断。catch 末尾的出口 `jmp` 恰好位于外层
  受保护范围（迭代器 close 或 finally 包装）结束之后，推断范围把它吞进 handler，于是 handler 越过外层范围。
- 修正（`exception_regions.cc`）：推断范围越过某个包含 handler 起点的受保护范围末尾，且超出部分全是无条件跳转时，
  在该末尾截断。按表这些跳转本就不受外层 try 保护，跳转也不会抛出，它们属于间隙。
- 剩余：finally 形状随后停在 `ExceptionControlError::kMultipleExits`。try 体正常出口先经过一个纯 `mov` 块
  （`r = a()` 的结果在 try 之后才写回），再汇入 catch 出口的同一延续，于是形成两个出口端口。
- 证据：新 fixture `tests/fixtures/isa/catch_exit_jump`（for-of 内 try/catch 调用监听器、对象累计；默认与 `-O0`，旧
  二进制默认级别失败），每级 9 例，比对迭代器 next/return 协议、监听器调用与捕获错误；2 个变异全部检出。big.abc
  11,113 → **11,117**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：环境序言之后的表达式参数默认值（`FunctionAbiError::kLength`）（2026-11-04，cc）

- 本地可复现：`f(t = g.k) { const h = () => this.x; return h() + t; }`。方法里有闭包捕获 `this` 时，es2abc 先执行
  `newlexenv; lda a2; stlexvar 0, 0`，再做默认值测试。字面量默认值早已支持这种环境前缀，表达式默认值的发现
  （`parameter_expression_discovery.cc`）却要求 header 里只有复制/二元/跳转/分支，于是没有候选，签名长度不符。
- 修正：新增 `ParameterEnvironmentPrefixEnd`，即 block 0 开头的方法环境序言：环境 push 与把入口值（receiver、
  new.target、callee、非默认形参）存入环境的词法存储。它不执行用户代码，不读取任何带默认值的形参。发现时跳过
  这段序言；证明的事件构造与 census 同样排除它，它留在残余函数体中。
  - 初始化器若读取该序言创建的单元（如 `t = () => this.x`，或读取被捕获的前一形参），census 仍拒绝，
    因为那时序言不能后移。
  - 带默认值的形参本身被捕获时（`t` 被闭包读取）走 captured default，不在本次范围内。
- 证据：新 fixture `tests/fixtures/isa/default_prologue`（读 import、读类绑定、读前一个默认值，以及字面量对照；
  默认与 `-O0`，旧二进制两级都失败），每级 30 例，比对 getter 顺序、`length` 与错误；2 个变异全部检出。big.abc
  11,110 → **11,113**，零回退、零文本变化；cohort 逐字节一致。其余 `kLength` 组（45 条）另有形状，其中 16 条是
  `x = undefined`：es2abc 只留下一条结果未用的 `stricteq`，没有分支。

## big.abc：经由 catch 到达的 await（`AwaitRegionError::kUnsupportedShape`）（2026-11-04，cc）

- 本地可复现：`try { await a(); } catch (e) { log(e); } await b();`（默认优化级别）。es2abc 只在函数开头装载一次
  resume-mode 常量（`ldai 1; sta v0`），之后每个 await 的 `getresumemode` 比较都读它。
- 原因：`await_region.cc` 的 `ProveThrowModeRegisters` 把每个 catch handler 入口播种为 0（未知），于是 catch 之后
  任何 await 都无法证明该寄存器仍为 1。
- 修正：catch 入口看到的是抛出指令执行前的寄存器，只有累加器换成异常值。用 `BuildExceptionDispatch`（固定的
  “文件顺序第一个匹配 try”）把每条受保护指令执行前的状态（清除累加器位）合并到它实际分派到的 handler 块。
  rethrow 的 handler 自身也是外层的受保护指令，外层 handler 因此照样得到正确的种子。分派无法构建时仍拒绝。
- 证据：新 fixture `tests/fixtures/isa/await_after_catch`（两个 try 内 if/else 两臂 await，其后再 await；catch 后
  await 并使用结果；默认与 `-O0`，旧二进制默认级别失败），每级 33 例，比对 resolved/rejected/thenable/同步抛出、
  catch 日志与 microtask 交错；2 个变异全部检出。big.abc 11,085 → **11,110**，零回退、零文本变化；cohort 逐字节一致。
  该失败组 128 → 53，其余越过此检查后停在后面的阶段（主要是 call-argument 组）。

## big.abc：内层带 abrupt 分支的嵌套 if 不再并成短路 decision（`DecisionPrefixError::kPrefixArms`）（2026-11-04，cc）

- 本地可复现：`if (v.s) { if (v.n) return null; if (g(v)) return true; } return null;`。内层最后一个条件的假边
  直接跳到外层 join，与外层条件共享假目标。
- 原因：`control_plan.cc` 的 `RegionalPredicates` 把外层条件与后面的 `g(v)` 规划成一条 `kRegion` decision，
  中间的 `if (v.n) return null;` 成了条件前缀。条件里只能容纳值选择（两臂会合），带私有 abrupt 臂的分支是语句，
  树正确拒绝（`kPrefixArms`）。
- 修正：follow 树遍历中，带 `private_terminal_` 臂的分支本身可以作为 decision 的最终谓词（`if (A && B) return 1`
  仍是 decision），但不能被跨越：被求值节点自身带这种臂、而找到的谓词不是它时，以及它的后代，都不形成
  regional 谓词，规划回到普通嵌套 if。
- 证据：新 fixture `tests/fixtures/isa/abrupt_prefix`（typeof 链 + 内层 return、守卫、真正的 `&&` 与带选择的 `&&`、
  循环内 break/continue；默认与 `-O0`，旧二进制两级都失败），每级 53 例，条件读取与调用顺序都纳入比对；2 个变异
  全部检出。big.abc 11,047 → **11,085**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：静态访问器与引用自身类的访问器（`ClassInitializerError::kFlow`）（2026-11-04，cc）

- 本地可复现：`export class W { static get normal() { return 1; } }` 失败；访问器体引用自身类（`get x() { return A.k; }`、
  `static set v(x) { O.seen = x; }`）时实例访问器也失败，除非恰好有静态初始化器提供 self order。
- 原因：`class_definition_projection.cc` 要求成员安装构成一条以类创建为根的私有 effect 链。
  - 只有静态访问器时，es2abc 照样 `ldobjbyname "prototype"`，结果被丢弃。访问器的 home 是类本身而非原型，
    这条读取没有归属，链在此断开。
  - 成员读取类绑定时，类创建后紧跟 `stlexvar`（类值存入自身环境）。只有 self order 才把它算作私有存储。
- 修正：
  - 未使用的自身原型读取（`FindClassPrototypeReads`）在其后有安装时归入该安装 corridor。这是类自身固定的内部
    访问器，不执行用户代码，与初始化器投影 finish 步骤的既有论证相同。
  - 存储类值本身（copy root 是该类创建）、且位于最后一次安装之前的词法存储，视为 corridor 私有。存储与安装都不
    执行用户代码，先后不可观察。它只参与顺序证明，不被拥有，仍照常输出。
- 证据：新 fixture `tests/fixtures/isa/static_accessors`（只有静态 getter/setter、静态与实例访问器混合、只有 setter；
  默认与 `-O0`，旧二进制两级都失败），每级 16 例，描述符（get/set、enumerable、configurable）与自有属性顺序都
  纳入比对；2 个变异全部检出。big.abc 11,007 → **11,047**，零回退、零文本变化；cohort 逐字节一致。
- 首版对 phased 图也调用 `FindClassPrototypeReads`（它只证明普通图），并把 corridor 外的未用读取判为失败，
  造成 1,268 条回退；改为只在普通图上发现、只吸收严格位于 corridor 内的读取、其他读取保持原有义务后为零回退。

## big.abc：hoisting prelude 中的词法存储（`InternalValueReason::kMixed`）（2026-11-04，cc）

- 本地可复现：模块内有非导出函数声明（`stlexvar` 存入模块环境）时，导出函数读取排在其后才存储的导出函数
  （`ldlocalmodulevar`，es2abc 因提升省略 hole 检查），读取值域为 mixed，`SemanticProofError::kInternalValue`。
  big.abc 中主要是生成的 protobuf 记录（`decodeXxxPB` → `_decodeXxxPB`）。
- 原因：`module_initialization.cc` 的 hoisting prelude 证明（被创建的函数在后续的连续创建/模块存储/移动执行完之前
  不可能运行）遇到 `LexicalStore` 即停止，后面的模块存储不计入快照。词法存储不执行用户代码、不抛出。
- 修正：两条 prelude 遍历（普通 flow 与 exception flow）都接受 `LexicalStore`；exception flow 仍要求该点没有
  本地 handler 分派。
- 证据：新 fixture `tests/fixtures/isa/prelude_lexicals`（排序在被调用者之前的导出调用者、非导出 helper、
  模块 `let` 状态复用，默认与 `-O0`；旧二进制两级都以该原因失败），每级 27 例，2 个变异全部检出。big.abc
  10,797 → **11,007**，零回退、零文本变化；cohort 逐字节一致。剩余 318 条同类失败为其他 producer。
- 顺带发现：调用实参中的后缀更新 `out.push(bb.bytes[bb.offset++] * k)` 为 `CallPlanError::kReference`
  （属 496 条 call-argument 组）。

## big.abc：try 中的 for-of 循环（`CatchRegionError::kNormalEntry`）（2026-11-04，cc）

- 本地可复现：`try { for (const x of a.codes) r.push(x); } catch (e) { log(e); }`，默认与 `-O0` 都失败，
  big.abc 中 184 条。
- 原因一：es2abc 把用户 try 的保护范围结束在 for-of 回边 `jmp` 之前，这条 `jmp` 落在 body 与 handler 之间的
  间隙里（属于外层作用域），回到 body 中途，被判为非法正常进入。无条件跳转不会抛出，归属哪个作用域都不改变
  异常分派。修正（`exception_regions.cc`）：body 末尾紧跟的无条件跳转，若目标严格落在 body 内部，则并入 body。
- 原因二：在另一个 handler 内（迭代器 close 的嵌套 catch），code_size 为 0 的 handler 推断范围只把“从方法入口
  正常可达”的代码当作 join；handler 内部没有这种代码，范围于是越过真正的 join，把 try 出口间隙跳转的目标也
  吞进 handler。修正：try 自身保护 body 沿非异常弧可达的代码也是 join（每个推断 handler 一次 O(N) 遍历，
  在既有 O(R·I) 上界之内）。
- 剩余（已确认在本改动之前就失败，与 try 无关）：`-O2` 寄存器分配把用户赋值/复制下沉进迭代器 close 代码
  （`mov v10,v0; mov v0,v4; mov v4,v10` 交换），close 的 private-state 证明按寄存器槽位一律视为私有，
  于是拒绝（`CompletionPortError::kCoverage`，big.abc 107 条）；for-of 内 `break` 在 `-O0` 为
  `TreeObligation::kDecisionEdgeCopies`；嵌套 for-of 在 `-O2` 为 `CloseEntryError` 3。
- 证据：新 fixture `tests/fixtures/isa/try_for_of`（for-of 推送、循环内 return、continue，默认与 `-O0`），每级
  100 例，迭代器 next/return 调用顺序、元素与 iterator 抛出都纳入比对；2 个变异（去掉 try、return 改 break）全部
  检出。big.abc 10,751 → **10,797**，零回退、零文本变化。

## big.abc：try 中两臂都离开 try 的短路条件 if/else（`ExceptionControlError::kCrossEntry`）（2026-11-04，cc）

- 本地可复现：`try { if (s && s.length) { L(o); } else { W(); } } catch (e) { E(e); } return o;`。单条件 `if (s)` 的
  同形代码已可完整反编译：两臂都以 try 出口结束、没有 join 的 if/else。
- 原因：短路条件构成 decision chain（共享臂 + join）。两臂没有公共后继时，规划器把另一臂当作 join
  （`common == exit_ ? other : common`）。于是共享臂（这里是 else 代码）在 try 中途以 try-exit 端口结束，
  `control_verify.cc` 正确拒绝“带延续区域内的正常终止端口”，否则 `W()` 会落入 `L(o)`。
- 修正：
  - `control_plan.cc`：在 try projection 中，若两臂都能到达正常终止端口（新增 `normal_ports_` 摘要），decision
    不设 join（`exit_` 标记），另一臂成为最后一个条件的 fallback，即 else 臂。printer 早已支持 decision 的
    alternate。仅在 join 不是 `exit_` 时才设置 `next`。
  - `control_verify.cc`：接受 join 为 `exit_` 标记、所在区域也没有延续的 decision。内层条件的 join 与首节点
    decision 的 join 比较，解引用 join 前要求存在 fallback 或 join。
  - 首版条件更宽（不限 projection、只看共享臂是否全 abrupt）造成 big.abc 30 条回退、349 条文本变化；缩窄到
    “projection 且两臂都到达正常端口”后为零回退、零文本变化。
- 证据：新 fixture `tests/fixtures/isa/try_short_circuit`（`&&`、`||`、三段 `&&` 且含调用的条件，两臂抛出或正常，
  默认与 `-O0`），每级 42 例；4 个变异全部检出。big.abc 10,627 → **10,751**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：常量回退寄存器被复用的 `??`（2026-11-04，cc）

- `CallPlanError::kReference`：`api.f((p?.length ?? 0) > 0)`。编译器在 `??` 的 header 块里装载 `0`，并把同一寄存器
  再用于后面的比较。`selection_truth.cc` 的 nullish 投影要求 header 中每个操作都参与真值方程，这个字面量定义
  使其判为不纯，`??` 没有 logical 投影，joint 消费者因此失败，callee 读取成为跨区域 root。
- 修正：header 纯度检查跳过 `IsSelectionConstant` 字面量定义（无效果、不可能抛出、不参与判定）。它仍是普通值，
  投影本身照常证明。
- 证据：新 fixture `tests/fixtures/isa/shared_fallbacks`（`> 0`、`=== 0`、`* 5`、直接 `p ?? 0`、存储；默认与 `-O0`），
  harness 记录 callee/属性 getter、`valueOf` 与取值，每级 140 例。`??`→`||` 等有意义的变异全部检出（`=== 0`
  变体用来区分 `''` 与 `0`）。big.abc 10,591 → **10,627**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：字段含嵌套选择的对象字面量调用实参（2026-11-04，cc）

- `CallPlanError::kReference`，`kCrossRegionValue`：`api.update({x: p?.x || d})`。callee 读取早于字面量分配和内层
  `p?.x`。直接实参形式（`api.update(p?.x || d)`）已经通过 reference route 成立：callee 引用随所有者链带到调用，
  内层选择经 joint selection 成为 route 成员。字面量在这条链上断开：字段定义没有结果，分配的结果有多次使用
  （每个字段的 base 加调用实参）。
- 修正：
  - `logical_evaluation.cc`：`ReferenceRouteIndex` 新增“经字面量”变体。字面量字段定义归属其分配，分配归属其
    外部消费者。`ReferenceObject` 推导该 route 的字面量对象（单个聚合，所有字段都在调用的所有者树中），规划器
    与验证器共用。Domain 允许 object 与 reference 同时存在。
  - 先尝试原有的 plain 所有者树，保留全部既有决定；只在它失败时才尝试经字面量的树，并在
    `LogicalReferenceRoute::literal` 记录所用变体，`VerifyLogicalValues` 重建同一变体。首版两种树混用时，
    big.abc 有 1 条已完整记录回退，改为 plain 优先后消除。
  - `joint_selection_use.cc`：字面量字段写入的值归属该字面量，字段自身的 base 使用不算观察。于是内层选择的
    joint 使用能根到调用。
- 证据：新 fixture `tests/fixtures/isa/literal_arguments`（默认与 `-O0`，`?.`+`||`、`??`、三元+`||`、多字段与多实参），
  harness 记录 callee getter、每个字段值 getter、字面量内容与调用顺序，每级 70 例；5 个变异全部检出（含把字面量
  提到 callee 读取之前）。big.abc 10,559 → **10,591**，零回退、零文本变化；cohort 逐字节一致。

## big.abc：派生构造器中读取 `this` 的条件实参（2026-11-04，cc）

- `CallPlanError::kReference`，`kCrossRegionValue`：派生构造器 `super()` 之后，调用的条件实参读取
  `this`（`log.info(this.a ? "x" : "y")`、`log.info("id:" + this.r?.id())`、`f(this.v ?? s, this.a && this.b)`）。
  每次 `this` 访问前都有已初始化检查（`throw.ifsupernotcorrectcall`，normal flow 中放置为 `kReceiverGuard`），
  它阻止了逻辑值融合，于是 callee 读取成为跨区域 root。
- 修正（logical value 路线与主规划器保持一致）：
  - `logical_evaluation.cc` 的 `Events`：receiver guard 不是独立事件。与主规划器相同，它的效果属于随后的
    原生 `this` 访问。
  - `logical_regions.cc` 的 `OwnedGuard`：选择分支中的 receiver guard（`kRequireInitialized`），只有在同块
    后续有对 `super()` 结果的 inline 或分支值（phi input）读取时才视为被拥有，检查因此仍在且仅在该读取
    处执行。孤立的检查仍是屏障。
- 证据：新 fixture `tests/fixtures/isa/derived_selections`（`?.`、三元、`??`/`&&`，默认与 `-O0`）。harness
  通过原型 getter 记录 callee getter、每个 `this` 属性 getter 与调用顺序，覆盖抛出的 getter，每级 108 例；
  5 个变异全部检出。big.abc 10,503 → **10,559**，零回退。cohort 3 条、big.abc 20 条已完整记录的文本变化
  是条件值内联到其消费者（例如 `new CustomDialogController({..., alignment: c ? A : B, ...})`、
  `this.phoneNo = (... )?.phoneNumToRegister()`）、`if` 测试中 `!!x` → `x` 以及临时名重编号，均已人工核对等价。

## ctest 长期失败清理：34 → 2（2026-11-04，cc）

此前 34 个失败项是会话开始时的基线，只被用来防止新增失败。现逐个定位：

- **引擎缺陷（2 处）**
  - `tree_flow.cc`：`PredicateSnapshots` 把“值等于某 snapshot 表达式的赋值”一律当作该 snapshot 的
    保存。自 `2a707dc0`（10-06，native receiver 存储复用）起，receiver snapshot 复用原生 `this`/`super(...)`，
    本身没有保存；把 `super(...)` 存入被捕获 cell 的普通赋值被误判，origin 不符而拒绝。现在 receiver-rooted
    的 source 跳过保存匹配（其 store 由自身 flow 检查）。修复 13 个 receiver/cell 测试（用 bisect 定位）。
  - `flow_kinds.cc`：每个带表达式的事件对该表达式的每个子节点建 kEffects 依赖。N 字段字面量的 N 个
    `kAggregateDefinition` 事件都指向整个字面量，形成 N² 条依赖（800 字段约 645k 条、约 50 MB），耗尽后续
    printer 预算。对象/数组/函数字面量的 `NormalValueEffects` 是与子节点无关的常量（`allocation`），定义事件
    的效果只取决于已提交写入；现在只有效果确实读取子节点类型时才建这些依赖
    （`NormalValueEffectsReadOperands`，与效果表放在一起）。修复 `literal_construct_test` 与 `mixed_literal_test`。
- **过时的测试预期**（行为本身正确或更好）：曾被当作 unsupported 的 opcode 现已支持（instanceof、
  dynamicimport、wide.callrange、deprecated ldobjbyvalue、ldnewtarget）→ 改用 non-executable 的 opcode；
  profile 2400 已支持 → 改用 static profile；register-effect reads 按 may-read 集合比较；libc++ 与 libstdc++
  的 SSO 差异 → 预算测试改为检查精确边界；10-24 的对象字面量方法名规则；elided 的无效语句或死初始化
  使用空边界范围；类名恢复（`class IconInfo`）、参数名恢复（`parent`）、声明形式的选择（`const $phi1 =`）与
  receiver 复用后的文本形式；class tree 样例的合成根 owner 与成员 owner 冲突；`array_pattern -O0`
  现在完整反编译（固定证据随之更新）。
- **仍开放（2）**：`file_generator_return(_loop)_source_test`。402 步 yield-return 生成器（2836 ops）的
  family 构造约 50 MB：同一 plan 分析（如 `EffectOrder`，每 op 约 550 B，线性）被约 8 个独立验证器各自
  重新推导，并按“已完成的验证 scratch 保守地持续计费”的规则叠加，留给 printer 的预算不足。属于预算模型
  的设计选择，未修改。
- 证据：ctest 34 → 2，无新增失败；cohort `csr142` 与 `csr141` 逐字节一致；big.abc 10,502 → **10,503**，
  零回退。唯一的文本变化是去掉一个永远不会求值的 `|| "成交额"`（前一操作数是真值常量）。

## big.abc：调用实参中结果被复用的前缀更新（2026-11-03，cc）

- `CallPlanError::kReference`（原 1,023 条中的主体，如 `s.charCodeAt(++i)` 之后再用 `i`）：
  成员读 `s.charCodeAt` 在 `inc` 之前执行，`inc` 结果有多处使用。主规划时 `inc` 是独立的 root
  事件，夹在读与调用之间，于是成员读只能成为 `kEffectSnapshot` root，调用引用不成立。
- 修正（`predicate_snapshots.cc`）：`BuildPredicateSnapshots` 让某个 consumer 的后续实参成为
  predicate snapshot（`($v = $arg1, ++$v)`）之后，同一 consumer 更早的、只因该事件才成为
  effect-snapshot root 的操作数（同块、唯一活跃使用、即此 use、角色可内联），若其事件区间现在
  恰好接上，就重新内联归该 consumer 所有，标记在 `EvaluationPlan::snapshot_operands`。
  `BeforeLogicalFusion` 把它们仍报告为原 root，独立的 evaluation 验证器不受影响；
  `VerifyPredicateSnapshots` 逆序重新推导每个重新内联操作数（必须有已选 snapshot 的后续兄弟，且
  区间首尾相接）并要求全覆盖。某个 consumer 的任一 snapshot 被撤回时，它的重新内联操作数一并
  恢复为原 root。
- 输出：`return $arg0.charCodeAt(($value2 = $arg1, ++$value2)) + $value2;`，保持取方法、数值转换、
  调用的顺序。
- 证据：
  - 新 fixture `tests/fixtures/isa/argument_updates`（默认与 `-O0`）：单个更新实参、计算成员调用、
    两个更新实参、循环中的转义扫描。harness 记录 getter、`valueOf` 与调用顺序，并覆盖 BigInt、
    抛出的转换和缺失的方法；引擎 TypeError 按类别比较，因为消息文本会引用源码拼写。
    有意义的变异全部检出。
  - big.abc 10,077 → **10,502**，零回退。5 条已完整记录的文本变化只是临时名编号变化
    （少分配了 root 临时名），代码相同。cohort `csr141/def` 与 `csr140` 逐字节一致。
- 仍开放：
  - 后缀形式 `s.charCodeAt(i++) + i`：实参是 `tonumeric` 结果，而 `inc` 位于它与调用之间，
    却被后面使用，需要另一种放置方式。
  - `CallPlanError:4` 余 597 条，尚未分类。

## big.abc：async 完成协议的三种编译布局（2026-11-03，cc）

- **throw 结尾**（`AsyncCompletionCheck::kResolve`）：每条路径都已 return/throw 的 async 体，
  编译器不生成末尾 `asyncfunctionresolve; return`，受保护区间以 `throw` 结束。现在整个体保留，
  该 throw 照常进入完成 catch（`async_completion.cc` 的 `settled_tail`/`body_end`）。
- **promise 寄存器规范化**（`kResolve`/`kPromiseIdentity`）：新版 ArkTS 编译器几乎在每条指令前
  `mov v1, v0`，并在 for-of 关闭的 try 前后把 promise 存到别的寄存器再搬回（`mov v14, v0` /
  `mov v0, v14`）。`NormalizePromiseRegisters` 在正常、挂起与异常边上做 must 数据流，求出每条指令前
  确定持有 promise 的寄存器（异常边只取可能抛出的指令；标量 move/常量与跳转不抛）。寄存器逐个
  判定资格：凡读取处都确定持有 promise 才合格（复用的临时寄存器保持普通）；promise 寄存器必须合格，
  且只被入口 store 与这些拷贝写。合格寄存器之间的拷贝删除，读改名为 promise 寄存器，然后原有
  布局证明在重建体上运行，报告的 PC 映射回原体。任何一步不成立则原体不变。
- **远汇合 await**（`kAwaitRegion`/`AwaitRegionError::kUnsupportedShape`）：await 结束 if/else 或
  switch 的一个分支时，resume 分支直接跳到汇合点，越过另一分支（本地 es2abc 也产生）。
  `FindFarAwaitBranches`（`await_region.cc`，汇合点不读累加器）找出这些协议；重建时在拒绝 throw
  后插入与该分支同宽的 `jmp 汇合点`，把分支改指向它，于是协议相邻，`FindAwaitRegions` 与下游
  消费者不变。插入的跳转报告其 throw 的原 PC（该 throw 属协议，从不保留）。
  两个重建共享 `Rebuild`（重编号、分支与 try/handler 区间重定基）。
- 证据：
  - es2abc fixture `async_throw_tails`（throw 结尾、常量 store 之后的 promise 拷贝）与
    `async_far_joins`（if/else、switch、嵌套分支中的 await；harness 记录每次结算的微任务 tick 数，
    使删去 `await` 可被检出），默认与 `-O0`，各 5 个变异全部检出。
  - 本地 es2abc 不产生的逐指令拷贝布局用测试专用 ABC writer 构造：
    `tests/isa/async_promise_copies_test.py`（await 协议内与 resolve/return 之间的拷贝、throw 结尾），
    1206 与 2400 两个 profile；5 个变异全部检出。
  - big.abc 9,961 → **10,077**，零回退、零文本变化；cohort `csr140/def` 与 `csr139` 逐字节一致。
- 仍开放：`AwaitRegionError:1` 剩 119 条、`kPromiseIdentity` 51 条、`kResolve` 约 28 条，
  未逐一分类。

## big.abc：自引用类静态字段中的数组字面量（2026-11-03，cc）

- `ClassSelfOrderError::kObservation`（75 条）：自引用类的静态字段含数组字面量
  （生成的查找表 `static ROWS = [Int32Array.from([...]), ...]`）。`ClosedClassFields` 不支持后，
  回退的私有 receiver 证明要求初始化器没有 capture barrier；而 `CapturesEnvironment` 保守地把
  缓冲数组字面量也算作 barrier。
- 修正（`class_self_order.cc`）：回退证明中，缓冲数组字面量子项不再阻止（不创建函数，不能导出
  环境）；对象字面量（可能含方法）与函数仍然阻止。
- 证据：新 fixture `tests/fixtures/isa/self_class_arrays`（默认与 `-O0`）；改表值的变异被检出。
  big.abc 9,934 → **9,961**，零回退、零文本变化；cohort `csr139/def` 逐字节一致。

## big.abc：phased 模块入口中的命名空间导入（2026-11-03，cc）

- `ModuleAliasError::kCoverage`（142 条，全部是模块入口）：带顶层 try 的模块入口是 phased，
  而 phased 的模块读取证明（`ProveExceptionModules`）不产生命名空间读取事实，guard 配对因此
  少于解析出的模块读取。
- 修正：phased 证明与普通证明一致地为 `getmodulenamespace` 产生 `kNamespace`（命名空间对象从不是
  Hole，无需 guard，提交值是语言值）；`phased_module_guards.cc` 校验该读取并配对为无 guard。
- 证据：新 fixture `tests/fixtures/isa/phased_namespaces`（`node:path` 命名空间，默认与 `-O0`）；
  改用其他导出成员的变异被检出。big.abc 9,861 → **9,934**，零回退、零文本变化；cohort
  `csr138/def` 逐字节一致。

## big.abc：phased 中经纯拷贝读取的接收者（2026-11-03，cc）

- `CallPlanError::kReceiver`（148 条，全部 phased）：在 try 中重新赋值的参数随后作为方法调用的
  receiver（`try { s = JSON.parse(s) } catch {} return s.map(...)`）。phased 图保留纯寄存器拷贝，
  属性读取的 base 是 receiver（phi）的内联拷贝，身份比较失败。
- 修正：`call_plan.cc` 与 `tree_operands.cc` 的 `Receiver` 在 base 与 receiver 不同时，沿内联、
  可擦除的单输入纯拷贝链比较；树校验改为按实际 base 子树（含拷贝）检查来源。二者相同时不走链。
- 证据：新 fixture `tests/fixtures/isa/phased_receivers`（默认与 `-O0`，9 个用例，含自定义
  receiver 的 `this` 身份）；丢失 receiver 的变异被检出。big.abc 9,768 → **9,861**（另有 3 条
  由拒绝变为带标记的部分输出），零回退、零文本变化；cohort `csr137/def` 逐字节一致。

## big.abc：try 之后的延迟赋值拷贝（2026-11-03，cc）

- `ExceptionControlError::kMultipleExits`（258 条）中常见
  `let r = null; try { r = JSON.parse(s); } catch {} return r;`：es2abc 把赋值的最后一次寄存器
  move 放在保护区之后，于是 try 的正常出口经过这个拷贝块，handler 直接到 join，区域出现两个
  出口。
- 修正（`exception_topology.cc` 的 `Forwarders`）：原本只把 finally 哨兵（Hole 值）拷贝块
  归入唯一进入它的分支；现在也接受寄存器拷贝块，条件是其结果只作为 join phi 的输入，
  且所在边从该块（或其后仅含跳转的块）离开。拷贝不会抛出，只在 try 正常出口执行，归入 try 体
  末尾不改变语义。作为谓词装载等其他用途的拷贝块仍保持原归属（第一版放宽过宽，在 big.abc
  导致 1 条回退，已据此收紧）。
- 证据：
  - 新 fixture `tests/fixtures/isa/try_deferred_assign`（默认与 `-O0`），`try_deferred_assign.mjs`
    21 个用例，覆盖正常、抛出、valueOf 抛出与仅首次抛出等路径；改 catch 赋值、去掉 try
    两种变异均被检出。
  - big.abc 9,656 → **9,768**，零回退、零文本变化；cohort `csr136/def` 与 `csr135/def` 逐字节一致。

## big.abc：类成员体内的对象字面量方法（2026-11-03，cc）

- `FamilyCreationCheck::kClassPreparationInput`（170 条，全部是模块入口）以及普通入口中的
  `FamilyPrepareError::kCallable`：类方法体内创建带方法的对象字面量（如生成的 RPC 回调
  `svc.exec({ onSuccess(r) {...}, onError(e) {...} })`）。`prepared_family.cc` 要求类成员族的
  非根成员只能是函数、生成器或箭头函数。
- 修正：非根成员若是方法可调用、且没有类 home object（`HomeObjectBinding::kNone`），就是
  对象字面量方法，予以接受。类方法只会是类上下文族的根，嵌套类的方法带 `kClass`，仍被拒绝；
  字面量方法本身沿用普通函数族中已校验的字面量路线。
- 证据：
  - 新 fixture `tests/fixtures/isa/member_literal_methods`（默认与 `-O0`），
    `member_literal_methods.mjs` 比较 receiver、捕获的参数、结果与方法属性（无 `prototype`）；
    改成箭头属性、改成 function 属性两种变异均被检出。
  - big.abc 9,496 → **9,656**，零回退、零文本变化；cohort `csr135/def` 与 `csr134/def` 逐字节一致。
- 剩余：字面量方法中的 `super`（`[1, 21]`）是另一缺口。

## big.abc：phased 创建者中的访问器类（2026-11-03，cc）

- `ClassInitializerError::kFlow`（263 条，全部是模块入口）：几乎所有 big.abc 模块都有注入的
  顶层 try/catch，模块入口因此是 phased 创建者。带访问器（`definegettersetterbyvalue`）和静态
  字段的类在这里被拒：phased 图保留纯寄存器拷贝，`ProjectClassDefinitions` 把共享的
  `prototype` 读取的拷贝当作未拥有的观察者，于是保留该读取；随后静态初始化投影认为它在调用
  前逃逸。
- 修正（`class_definition_projection.cc`）：原型读取的观察同样穿透纯拷贝（与同一函数中类值
  观察的规则一致）。
- 证据：
  - 新 fixture `tests/fixtures/isa/phased_class_accessors`（默认与 `-O0`），`phased_class_accessors.mjs`
    比较 descriptor、访问器行为、静态值与模块状态；改名 getter/setter 两种变异均被检出。
  - big.abc 9,379 → **9,496**，零回退。1,045 个已完成文件文本变化，全部只是删除无用的
    `$v.prototype;` 语句并直接绑定类（逐个按模式核对）。读取新类自身的 `prototype` 不可观察，
    与既有原型投影的论证相同。cohort `csr134/def` 与 `csr133/def` 逐字节一致。
- 剩余：phased 创建者中静态初始化读取自身类名（`static FAIL = -Result.SUCCESS`）仍需
  class-inner 初始化的 phased 路线（`SemanticProofError:3 > InternalValueReason:6`，535 条）。

## big.abc：默认参数中的调用与构造（2026-11-03，cc）

- `DefaultBodyError::kProof`（297 条，其中 241 条是生成的 protobuf
  `encode(message, writer = _m0.Writer.create())`）：参数表达式证明只接受读取、一元/二元、
  guard 与拷贝，不接受调用。
- 修正：
  - `parameter_expression.cc`：接受寄存器实参的值调用、成员调用与 `new`。成员调用的
    receiver 必须正是其 callee 读取的 base 值，这一重复使用即原生被抑制的 receiver，
    不计为第二个消费者，后序重推导也跳过它。
  - `parameter_expression_tree.cc`：构建并独立校验 `CallExpr`/`ConstructExpr`。
  - `function_abi.cc`：非字面量默认值已移出函数体图，函数体参数统计不再计入签名子树中的
    引用（签名内的形参读取由 `VerifyParameterExpressionTree` 单独校验）。这同时修复了既有
    缺口：`f(a, b = a + 1)` 中 `a` 在函数体内未使用时被拒。
- 证据：
  - 新 fixture `tests/fixtures/isa/default_calls`（默认与 `-O0`），`default_calls.mjs`
    17 个用例；丢失 receiver、少调用一次、改为函数体内无条件赋值三种变异均被检出。
  - big.abc 9,129 → **9,379**，零回退、零文本变化；cohort `csr133/def` 与 `csr132/def` 逐字节一致。
- 剩余：默认值中的数组/对象字面量（如 `new Map([[a, 1]])`）仍拒绝。

## big.abc：ISFALSE 测试的逻辑选择（2026-11-03，cc）

- `TreeObligation::kDecisionPrefix`（479 条）中常见 `if (!q || (p[q] && d[q])) return;`：
  es2abc 把 `&&` 物化成值，用 `callruntime.isfalse` 加相反的跳转测试左值。`FindLogicalRegions`
  只认 `ISTRUE`（ToBoolean），所以没有逻辑区域，`||` 判定链的后半段无法表达。
- 修正（`logical_regions.cc`）：同时接受 `LogicalNot`，跳转极性取反，真值方程记为补集。
  同一分支已由条件表达式区域认领时，逻辑区域让出（避免同一分支两个 owner；旧编译器
  的 `isfalse` 形态原本就由条件表达式路线恢复，cohort 一度出现 35 条回退，即为此因，已修正）。
- 证据：
  - 新 fixture `tests/fixtures/isa/negated_logicals`（默认与 `-O0`），`negated_logicals.mjs`
    80 个用例；改变 `||`/`&&` 结合、交换操作数、否定范围三种变异均被检出。
  - big.abc 9,084 → **9,129**，零回退；448 个已完成文件文本变化，均为语句形式
    `if ($v = A) { $v = B; }` 改写为原生 `A && B`，抽查确认等价。cohort 与 `csr131/def`
    逐字节一致。
- 剩余：`&&` 的右值是保留值（参数或已保存的值，arm 内没有产生者）时仍不成区域，
  需要 tree_flow、selection_truth 与 Domain 同时支持快照右值。

## big.abc：自引用的派生类（2026-11-03，cc）

- `ClassInitializerError::kFlow`（496 条）的主因：派生类（`class F extends Exception`）带静态
  字段且引用自身名字。`FindClassSelfStores` 只认基类：要求类创建紧跟类作用域环境分配；
  而派生类的 heritage 读取与其 TDZ guard 位于两者之间（规范中 heritage 本来就在新的
  class scope 里求值）。
- 修正（`class_self.cc`）：分配到创建之间允许一条线性的 heritage 事件链；不得创建函数/类、
  读取新环境本身（depth 0）、写任何环境或 push/pop 环境。其余检查不变。
- 证据：
  - 新 fixture `tests/fixtures/isa/derived_self`（三个源文件，默认与 `-O0`）与 Node 差分
    `derived_self.mjs`；改 heritage、改静态初值两种变异均被检出。
  - big.abc 8,968 → **9,084**，零回退、零文本变化；cohort `csr131/def` 与 `csr130/def` 逐字节一致。
- 已知限制（基类同样存在，HEAD 即拒绝）：同一模块中一个类的静态初始化读取自身名字，
  另一个类又需要 closed self order 时，`SelfOrder` 在前者处提前返回，后者拿不到证书。

## big.abc：phased 中选择之前的实参（2026-11-03，cc）

- 剩余 `CallPlanError::kReference` 中最大的 phased 形态来自装饰器降级：
  `Object.defineProperty(C.prototype, "x", decorate(...) || desc)`。phased 图里每个可能抛出的
  操作各自成块，被调方法读取与选择之间较早的实参（如 `C.prototype`）原本被当作"移动的前缀
  快照"，随后因为它的使用者是外层调用而被 `Scope` 拒绝。
- 修正（`phase_selection_operands.cc`）：属性读取与选择 header 之间、属于同一调用、位置在
  选中实参之前的实参（整体内联、同一 catch、无本地 stage），记录到 `PhaseSelectionOperand::operands`，
  与被调读取一样通过 `phase_references` 内联提交；校验器重新计算并逐项核对。这正是源码从左到右
  的求值顺序，是 `LaterOperands` 的对称情形。
- 证据：
  - `phased_operands` fixture 新增 `asyncEarlier`、`tryEarlier`、`asyncAround`，差分 96 个用例
    （默认与 `-O0`）。harness 改为在 catch 返回错误对象后按类型归一化，因为 V8 的
    TypeError 文本依赖拼写。交换两个较早实参的变异被检出。
  - big.abc 8,722 → **8,968**，零回退、零文本变化；cohort `csr130/def` 与 `csr129/def` 逐字节
    一致；ctest 失败集合与已知基线相同。

## big.abc：原生 optional 成员调用 `o.m?.(...)`（2026-11-03，cc）

- 剩余的 `CallPlanError::kReference` 中，有 269 条是成员读取作为 predicate snapshot
  被调用（抽样 40 条中 38 条是 `o.m?.(args)`）。快照会丢失 receiver，以前只能拒绝。
- 统一方案：CallPlan 的 guarded `MemberCall` → 树中 `CallReference::kGuardedMember`。
  它只能由已有的 nullish 投影打印（与 `kTemplateObject` 只能由已识别结构消费的先例一致）。
  - 准入：读取必须是 predicate snapshot，除 callee 外只被纯 null/undefined 比较观察；
    receiver 是该读取自己的 base。
  - 投影：只要 optional 访问点是 guarded 调用，base 就换成 formation `($v = o.m)` 里的
    MemberExpr。调用、后续成员、后续调用三种链形都适用，赋值不物化。
  - 拒绝：`$v` 的任一其他读取在规划结束时拒绝；未投影的 guarded 调用在 printer 中拒绝。
  - 修正：实现中先发现 `o.m?.(a).x` 打印成 `($v = o.m)?.(a).x`（receiver 丢失），已改为
    在投影入口统一替换 base，并加入差分覆盖。
- 证据：
  - 新 fixture `tests/fixtures/isa/optional_member_calls`（es2abc 默认与 `-O0`），
    `optional_member_calls.mjs` 82 个用例。覆盖 receiver、读取次数与顺序、null/undefined/
    非函数/抛出、计算 key、三种链形、`super.n?.()`/`this.n?.()`。
  - 改成值调用 `(0, o.m)?.()`、去掉 `?.`、读取两次、`.x` 改 `?.x` 四种变异均被检出。
  - big.abc 8,511 → **8,722**，零回退、零文本变化；cohort `csr129/def` 与 `csr128/def`
    逐字节一致。
- 剩余：phased 流中同一形态的读取是 root 临时值而不是 snapshot，仍拒绝；`o.m?.(a)?.b`
  仍拒绝；未使用的 `let $v;` 声明保留（可读性问题，计划清理）。
- 同时观察到 phased 中 `o.m(await x)` 形态（`await` 按设计不内联进外层表达式，属于独立的
  设计变更）。

## big.abc：方法调用的条件实参（2026-11-03，cc；目标"覆盖 isa.yaml 与 big.abc 反编译"）

- 起点：big.abc 8,440 complete / 5,478 refused。最大的拒绝原因是
  `CallPlanError::kReference`（1,247 条）：被调方法的属性读取必须内联进调用，但证明失败，
  读取只能落成临时变量，接收者因此丢失，整条记录被拒。
- 两处统一修正，都扩展已有的证明，没有新增并行机制，也不按样例特判：
  - **phased（try 体与 async 函数）**：`phase_selection_operands.cc` 原本要求从最后一个
    选择的 join 到调用之间没有任何效果。新增 `LaterOperands`：这段区间里的效果只允许来自
    同一调用中位置更靠后的实参（整棵子树都内联在该调用里），并且派发到同一个 catch。这正是
    源码从左到右的求值顺序。例：`async f(o,a){ o.init(a ? 1 : 2, a.v) }`。
  - **同一调用的多个条件实参**（normal 与 phased）：`o.m(a ? 1 : 2, b?.y)` 中前一个选择的
    唯一使用者（调用）在后面的块里，单独证明必然失败，以前也就从未进入引用路线。现在
    `IndexSelections` 把这种跨块的唯一实参使用标为 `reference_only`：单区域证明跳过它，
    只由该调用的联合引用路线（从属性读取经所有兄弟选择到调用的同一区间证明）消费并提交。
    这个标记只依赖融合前的计划，构建与校验得到相同的结果。
- 证据：
  - 新 fixture `tests/fixtures/isa/phased_operands`（es2abc 默认与 `-O0`），Node 差分
    `phased_operands.mjs`：比较每次读取与调用的顺序、接收者、实参、结果、捕获与拒绝的
    错误，共 72 个用例。把后面的实参提前求值、丢失接收者两种变异均被检出。
  - big.abc 8,440 → **8,511**，零回退。第一处改动有 6 个文件文本变化（`new X(...)`
    实参改为内联、条件表达式等价改写），已逐一核对等价；第二处零文本变化。
  - 620 用例 cohort（`build/review/csr128/def` 对比 `csr127/def`）620 → 620，无文本变化。
- 剩余：`CallPlanError::kReference` 仍有 1,160 条，主要是嵌套形态：
  - 谓词链，如 phased 中的 `!!p ? … : …`；
  - 内层调用的可选链结果再经 `??` 作为外层调用的实参；
  - phased 中常量默认值的 `??`（es2abc 把常量提到测试前，再在两个块里分别拷贝进 join）。

## 已废弃指令：捕获存储、模板对象与全局记录（2026-11-03，cc；ISA 覆盖）

- cohort 现状：620 条含代码的记录全部 complete。其余 387 条是 `kNoModule`（注解/类型记录，
  既不是模块也不是脚本，没有可反编译的代码）。所以"620 个用例"已经全部完成，剩下的目标是
  isa.yaml 覆盖。
- 本轮沿用统一的操作数来源槽方案：deprecated 指令归入其当前形式的类型化操作，没有新增专用
  操作或源码形式。
  - `DEPRECATED_STCONST/STLET/STCLASSTOGLOBALRECORD`：与当前形式调用同一个
    `StGlobalRecord`（CONST 为 isConst=true，LET/CLASS 为 false），归入 `GlobalAccess`
    init-const/init-mutable；ID32 只接受不被 uint16 截断的值。唯一的生产代码改动在
    `global_access.cc`。
  - DEPRECATED_STLEXVAR（三种宽度）、POPLEXENV、GETTEMPLATEOBJECT 原本已经提升，只缺差分
    证据，本轮补上。
- 测试构造：
  - builder 新增 `script` 模式（写 `isCommonjs = 0` 代替 `moduleRecordIdx`，与 es2abc 的
    merged 脚本一致）；默认关闭，已有 fixture 字节不变。
  - deprecated 差分新增三类 fixture：捕获闭包（STLEXVAR + POPLEXENV）、标记模板（按 es2abc
    的指令序列构造，`template` family 校验 strings/raw/冻结/同站点同一性）、全局记录脚本
    （`global_scripts.mjs` 的 `deprecated_records`，含 const 写入 TypeError）。
  - harness 中原样返回的对象/符号按参数位置比较。
  - 植入的变异（丢失捕获值、改写模板字符串、去掉标签、const 改 let、改初值）均被检出。
- 补充：STOWNBYNAMEWITHNAMESET（两种宽度）。当前 es2abc 已不再生成这条指令，用 builder 构造
  `{p: function (x) {…}}`：被重命名的函数取 es2abc 的匿名名 `#*#`，因为 enclosure 只接受原名
  为空、由属性键命名的函数。`object` family 比较自有键、descriptor 以及函数的 name/length/结果；
  错误键、预先命名的函数两种变异均被检出。
- 证据：
  - ledger SupportedVerified 247 → 257，SupportedUnverified 6 → 0，Unmeasured 51 → 47；
  - `isa_deprecated_evidence_test` 只有这三个 global-record 变体由拒绝转为提升，其余不变；
  - `isa_|global|template` 相关测试只有已知的 `isa_misc_evidence_test` 失败（HEAD 已失败）。
- 剩余 deprecated（23 个）：
  - LDOBJBYVALUE（慢路径从 acc 读 key）、SETOBJECTWITHPROTO（需要自己的结果规则）、
    LDSUPERBYNAME/VALUE（等 home object fixture）；
  - 旧的模块变量（按名字的 LD/STMODULEVAR、GETMODULENAMESPACE）；
  - 旧的生成器/async 协议（RESUME/SUSPENDGENERATOR、GETRESUMEMODE、ASYNCFUNCTION*、
    ASYNCGENERATORREJECT）；
  - 字面量与类（CREATEARRAY/OBJECTWITHBUFFER、CREATEOBJECTHAVINGMETHOD、
    DEFINECLASSWITHBUFFER、LDHOMEOBJECT）；
  - LDLEXENV、GETITERATORNEXT。

## 测试耗时：图测试并行化与补全关系热点（2026-11-03，cc；用户要求"测试太久，请修复"）

- 原因：全量 ctest（`-j 6`）墙钟 3392 s。其中约 2500 s 来自 10 个图测试：它们 RUN_SERIAL，
  每个都串行地为每个 batch 启动新的 Node worker（单个 shopping 分片约 550 s）。另外，
  `abc_structure` 处理 NodeAPILoadModuleWithInfo 需要 45 s，三个 CLI 测试会重复导出它。
- 测试侧，不改变任何用例与断言：
  - 新增 `tests/integration/worker_pool.mjs`。每个 batch 仍然是独立进程，保留原有的 60 s
    超时；并发数由 `ABCD_GRAPH_WORKERS` 控制（默认 1）。RUN_SERIAL 的测试取 6-8；非串行
    测试取 3，并通过 PROCESSORS 3 预留 CTest 槽位。
  - navigation、window、community、content 四个 harness 改用该池，结果按请求顺序汇总。
  - 每个 trace 事件的实参只 normalize 一次，输出逐字节一致。
  - `result_cache.mjs` 的键改为入口模块的传递闭包，不再是整个目录：修改无关 harness 不再
    使全部缓存失效。路径无法静态跟踪时退回整个目录。
- 引擎侧（输出逐字节一致）：
  - `BasicCompletionValues` 的节点 intern 由有序 map 改为哈希；
  - trie 深度由固定 32 层改为 bit_width(SSA 值数量)，越界键报 kInput；
  - `RawEventArena::Step` 内联。
  - NodeAPILoadModuleWithInfo 45 s → 13 s；big.abc 导出 311 s → 223 s，新旧二进制输出
    0 文件差异；cohort 620 无文本变化。
- 结果：
  - 关闭缓存时，10 个图测试 805 s 全部通过（shopping 分片 550 s → 139 s，window 232 → 60，
    community_ability 209 → 74，content 174 → 51）。
  - 全量 ctest 命中缓存时墙钟 455 s，冷启动约 1200 s（此前 3392 s）。
  - 失败集合与 HEAD 相同（35 个）。

## 派生类构造器中的实例字段；家族写入归属实例初始化器（2026-11-03，cc；InstanceInitializationError 阻塞）

- 派生构造器：es2panda 在每个直接 `super()` 之后紧接着发出 `CALLINIT`。
  `ProjectDerivedInstanceInitialization` 要求 SUPERCALLTHISRANGE/wide/SUPERCALLSPREAD/
  SUPERCALLFORWARDALLARGS 之后只有对结果的寄存器移动、至多一个
  `THROW.IFSUPERNOTCORRECTCALL 1`，然后是对该结果的 `LDLEXVAR 0, slot; CALLINIT`；窗口内
  不允许分支目标、try 边界或 handler，槽位不允许有其他读取。原生 `super()` 先绑定 this
  再初始化字段（ECMA-262 SuperCall 第 9-10 步），因此每一对指令都换成 NOP。箭头函数里的
  super 和被 try 切开的窗口仍然拒绝。
- 基类构造器入口前缀额外接受 rest 参数拷贝（只从本帧实参分配，不执行用户代码）；默认参数
  表达式仍然拒绝，因为原生 [[Construct]] 会先初始化字段、后求值默认参数。
- 家族写入覆盖：实例初始化器的 DEFINEMETHOD 归属其类创建（与静态初始化器相同），它的环境
  存储由原生字段语法消费，不打印。`VerifyLexicalStores` 以排序输入接收这些已消费的存储，
  逐条二分校验。此前，只要记录的家族里还有第二个成员（例如带字段的类旁边有一个导出函数），
  整条记录都会被拒绝。
- 证据：
  - 新测试 `isa_compiled_sources_test`（合并原 api12_forms）：`derived_fields`（带参数、
    spread、隐式构造器、两个分支中的 super；default 与 O0），比较实例自有属性的顺序与
    descriptor；四个植入的变异全部检出。
  - `class_initializer_composition` 中的 `instance_derived` 由拒绝转为发布，并通过 8 个场景
    的 Node 差分。
  - cohort 620 → 620，无回退、无文本变化；big.abc complete 8440，无回退、无文本变化。
  - 全量 ctest 有 35 个失败，与 HEAD（f084b69c）在同一集合上逐一相同，没有新增。
    `isa_misc_evidence_test` 在 HEAD 已失败：`array_pattern-O0` 已经可以发布，测试期望过时。
- 仍然拒绝：捕获环境的初始化器、private names、箭头中的 super、try 内的 super。

## 已废弃指令：统一的操作数来源槽（2026-10-30，cc；用户决定"支持 + 手工构造 fixture"）

- 多数 `0xfc` 前缀的 deprecated 指令与当前形式执行同一个运行时操作，区别只是某个操作数从
  寄存器而不是累加器读取。做法是在已有的类型化操作上记录该操作数的来源槽，不新增 deprecated
  专用操作或源码形式（设计见 `docs/design/deprecated-operand-sources.md`）：
  - `OrdinaryCall`/`ReceiverCall` 增加 `callee` 槽：CALLARG0/1、CALLARGS2/3、CALLRANGE、
    CALLTHISRANGE（计数含 receiver）、CALLSPREAD（与 APPLY 同为 `CallSpread`）；
  - `NamedRead` 增加 `receiver`：LDOBJBYNAME（ID32 只接受不被 uint16 截断的值）；
  - `PropertyDelete` 增加 `key`：DELOBJPROP；`DynamicImport` 增加 `specifier`：DYNAMICIMPORT。
  - register effect、call operands、value operands 都读取记录的槽，value IR 与当前形式一致，
    源码层不需要改动。
  - 融合属性调用的指令模式匹配器要求属性值经累加器流入调用，因此只接受累加器 callee/receiver；
    寄存器来源的调用走通用 SSA 值路由（`a.p(b)`、`a.p(...b)` 由此得到）。
- 仍然拒绝：
  - LDOBJBYVALUE：慢路径从累加器读 key（interpreter-inl.cpp:5661）；
  - SETOBJECTWITHPROTO：保留的累加器不是目标对象，需要先有自己的结果规则；
  - LDSUPERBYNAME/LDSUPERBYVALUE：等 home object fixture；
  - GETITERATORNEXT：属于旧的 for-of 协议片段。
- 证据：
  - 新测试 `isa_deprecated_source_test`：17 种形式 × DYNAMIC1206/DYNAMIC2400 共 34 个 builder
    fixture，Node 差分覆盖 unary/call/named/delete/import/spread/method/spreadcall 八类输入
    （结果、promise 结算、异常、转换/getter/proxy trap/receiver 轨迹），植入的变异（错误
    receiver、多余实参、`Object.assign` 替代 spread、字符串化 delete key）均被检出；
  - 新测试 `isa_concurrent_result_source_test`（`"use concurrent"`，CALLRUNTIME_NOTIFYCONCURRENTRESULT）；
  - `deprecated_variants.json` 中 10 种形式在 4 个有 pinned 语义的 profile 上的 lift/recovery
    快照由 refused 变为 ok，current 快照只增加累加器 `callee` 角色；
  - big.abc 8,440 不变（regression 构建，314 s，峰值 RSS 245 MB），零回退、零文本变化；
    620 用例 cohort `csr124/def` 与 `csr123/def` 逐字节一致；全量 ctest 1008 项，失败 34 项，
    全部属于已知失败清单。

## 被自身方法捕获的类：静态初始化器与成员投影（2026-10-29，cc；ClassInitializerError 阻塞）

- 方法里的箭头函数引用类自身时，模块在环境清理 try 中创建类，并先把类写入自身的词法单元
  （self-store），再安装成员、调用静态初始化器。两处检查拒绝了这种顺序：
  1. 静态初始化器投影要求 self-store 未被其他投影认领；而同一个类创建的实例初始化器投影已经
     把它认领为自己的有序效果。同一创建的认领不是冲突，现在接受。
  2. 成员定义投影只在 self-order 带有 installations 时才把 self-store 视为该创建的私有存储；
     phased creator 的 self-order 只携带 stores。self-store 对成员安装同样不可观察，所以条件
     改为"有 installations 或 stores"。
- 仍然拒绝（语义原因）：`static t = this.s + 1` 这类读取 receiver 的静态初始化器。`this.s` 可能
  执行用户 getter，而 getter 读取的类单元在输出中要到类表达式之后才赋值。
- big.abc 中剩余约 495 条同类拒绝来自 ArkTS 编译器的产物，纯 JS 构造的样例还复现不出来，留作
  后续。
- 证据：新 fixture `captured_static_classes`（default、O0）Node 差分：静态字段、访问器描述符、
  实例字段、捕获类的箭头；植入的变异能被检出。两个探针此前都被拒绝；
  big.abc 8,440 不变（regression 构建），零回退、零文本变化；620 用例 cohort `csr122/def` 与
  `csr121/def` 逐字节一致；全量 ctest 1006 项，失败 34 项，全部属于已知失败清单。

## 对象字面量实参字段中的条件值（2026-10-29，cc；CallPlanError 阻塞）

- `o.play(a, {iterations: v ?? 1, delay: a.delay})`：裸边分支只在合并值属于未满足成员
  Reference 的实参时才被接受，而 `ReferenceArguments` 只沿内联消费者链传播。对象字面量的字段
  定义由字面量计划放成 initializer，不是内联消费者，所以字段里的条件值不被视为实参。
- 修复：第一次传播之后，凡是分配结果的某个实际使用属于这类实参的对象字面量（分配可能是跨越
  选择区域的快照，所以看值的使用而不是 placement），就把它的字段定义标为实参，再传播一次到
  字段值。
- 仍然拒绝：`{left: (v ?? 0) * a}` 这类字段值是算术表达式的情况，停在后面的逻辑覆盖检查。
- 证据：
  - `selection_arguments` fixture 增加字面量实参用例（getter 顺序、字段顺序），两种构建 Node
    差分通过，植入的变异能被检出；
  - big.abc 8,367 → **8,440**（regression 构建，316 s，峰值 RSS 233 MB），零回退、零文本变化，
    新增输出全部通过语法检查；620 用例 cohort `csr121/def` 与 `csr120/def` 逐字节一致；全量 ctest
    1005 项，失败 34 项，全部属于已知失败清单。

## async 完成协议：经寄存器拷贝的 promise（2026-10-29，cc；AsyncCompletionCheck 阻塞）

- `AsyncCompletionCheck::kPromiseIdentity`（约 640 条）：优化构建在 try 开始处把 promise 拷贝到
  另一个寄存器（`mov v1, v0`），外层完成 catch 用这个拷贝 reject（`asyncfunctionreject v1`）。
  原有检查要求 resolve/reject 的寄存器就是 promise 寄存器。
- 修复：`PromiseCopy` 证明拷贝在 catch 可能进入的每个点上都持有 promise：它是完成 catch 保护区
  的第一条指令；区内每次写它都再次从 promise 拷贝，除这些拷贝外区内没有任何指令读它；promise
  本身在区内不被改写；普通控制流只从区的起点进入。于是这些拷贝属于协议，与 resolve 一起从规范化
  后的函数体中删除；指向被删拷贝的分支（`RebaseBranches`）和 try/handler 边界
  （`RebaseAsyncHandlers`）都移到下一条原始指令。
- 证据：
  - 新 fixture `promise_copy`（default、O0）Node 差分：resolve、内层 catch、try 之外的 reject、
    try 边界上的拷贝；植入的变异能被检出；
  - big.abc 8,216 → **8,367**（regression 构建，309 s，峰值 RSS 237 MB），零回退、零文本变化，
    新增输出全部通过语法检查；620 用例 cohort `csr120/def` 与 `csr119/def` 逐字节一致；全量 ctest
    1005 项，失败 34 项，全部属于已知失败清单。
- 后续：更一般的形式（拷贝链经过多个寄存器、寄存器被复用、resolve 与 return 之间也有拷贝）需要
  must/may 值分析；这些函数随后停在 await 协议内部插入的 spill 拷贝上，单独处理。

## phased 路由上的条件值与逻辑值（2026-10-29，cc；CallPlanError 阻塞）

- 剩余的 `CallPlanError::kReference` 中很大一部分在 phased 路由上（async 函数、带 try 的函数）：
  `o.set("k", t.p ? "a" : "b")`、`o.def("n", f() || x)`、`o.set("k", t ?? "x")`。O0 构建能通过，
  优化构建不能。phased 选择发现（`phased_selections.cc`）有两个缺口：
  1. 分支本身就是携带 phi 拷贝、直接进入 join 的裸边时，`arm()` 立即拒绝；
  2. phased 图保留寄存器拷贝，phi 输入是生产者结果的已验证别名（`lda.str "a"; sta v4`），
     而比较只对字面量分支解析别名。
- 统一修复（与普通路由的裸边规则相同）：分支的 tail 改为可选，裸边分支只转发已经可用的值
  （与原有"惰性分支"共用 `inert`）；路径绑定对裸边要求分支边直接进入 join；所有分支都按已验证
  的别名解析 phi 输入。
- 文本变化：phased 路由上原先输出为 if/else 加 phi 变量的条件值，现在折叠成 `?:`、`||`、`??`。
  big.abc 中 708 条已完成记录的文本因此变化，逐条自动分类：每一处差异都是删除 if/else 赋值，
  全部通过语法检查；抽查（如 `X = ObservedV2(X) || X`、`getShared() ?? new LocalStorage()`）
  语义一致。620 用例 cohort 中 7 条文本变化，逐条对照原始源码确认等价。
- 证据：
  - 新 fixture `phased_selections`（default、O0）Node 差分：getter 顺序、receiver 绑定、
    被测值只求值一次、只求值被选中的分支、try 内抛出、await 之后的使用；植入的变异能被检出；
  - `guarded_reference_transports_source_test` 原先把优化构建固定为调用引用拒绝；现在它发布，并走与
    O0 相同的 13 种模式 Node 差分与变异检查（比较次数 26 → 52）；
  - big.abc 8,147 → **8,216**（regression 构建，297 s，峰值 RSS 230 MB），零回退；文本变化 708 条
    即上述折叠；620 用例 cohort `csr119/def` 与 `csr118/def` 完成数一致、7 条文本变化如上；全量
    ctest 1004 项，失败 35 项：34 项已知，另一项正是 `guarded_reference_transports_source_test`
    的旧固定，已改为差分。

## 优化构建中的单层 for...of（2026-10-29，cc；CatchRegionError 阻塞）

- `CatchRegionError::kNormalEntry`（966 条）：优化构建里连最简单的 `for (const x of xs) f(x)` 也被
  拒绝。es2abc 的优化器会改写 O0 中 iterator close 的几个部分：
  1. 删掉 close 自身 try 的死 catch 存储（`sta vN`）。handler 的声明长度变为 0，起点同时是
     close 正常完成后共享的 rethrow（`lda exc; throw`），普通边于是跳进了 handler。
  2. 删掉死的 `done = true` 存储；或者寄存器分配把它写到另一个寄存器，再经过拷贝让抛出路径的
     handler 读到。
  3. 在循环体里加入寄存器 spill 拷贝（`mov v6, v3`），把 close 状态带进 handler 寄存器。
- 统一修复（全部是对已有证明的推广，没有新增形状特例）：
  - `ExceptionRegions`：任何普通弧都会到达的 handler 起点也视为 join，即空 catch `[b, b)`，
    与原有"从入口正常可达"的规则一致（原规则看不到 handler 内部的普通弧）。`original_flow`
    的复核同步接受空 handler 区间，以及只作为非活跃区域出现的零长度保护区间。
  - `close_entries`：guard 的 `true` 存储改为可选。找不到时取最近的支配分支：它测试一个寄存器
    支撑的布尔值，并在该值为真时绕过读取；如果分支与读取之间有字面量 `true` 存储（可以写到别的
    寄存器），就记为 guard 的 write。状态证明不再要求同一个寄存器，而是沿 SSA 拷贝与 phi 反向
    追踪：遇到的每个布尔字面量要么是支配首次 advance 的 false 初始化，要么是协议拥有的 close
    存储（区分"经累加器存入的字面量"与"寄存器之间的拷贝"）。存储之后状态位于被写入的寄存器，
    所以"存储与读取之间不得改写状态"按该寄存器检查（原寄存器可能已被复用）。`CompletionGate` 与
    `DerivedClose` 的 write 改为可选，并携带状态寄存器。
  - `for_of_evaluation`：协议区域的 catch 值即使没有使用，也由该协议认领（否则会成为找不到
    catch 作用域的 catch 参数）。在没有 completion port 图时，先按原规则建计划；只有原规则以
    correspondence 拒绝时，才重试并吸收循环体中的纯寄存器拷贝（其结果已被反向活性证明不可观察）。
    这样已有计划逐字节不变。
- 仍然拒绝：嵌套 for-of（外层状态被跨块 spill，并有跳到外层 try 末尾的边）、数组解构
  `for (const [k, v] of m)`（模式内部还有一个迭代协议）、外层 try 包住的 for-of、无条件 `break`
  （走到 completion port 的激活检查），合计约 300 条。`exception_throw_domain_source_test` 与
  `isa_recovery_variants_test` 中这些仍被拒绝的优化构建 fixture 改为固定新的失败原因链（原先停在
  catch 区域阶段，现在走得更远）。
- 证据：
  - 新 fixture `optimized_for_of`（default、O0）Node 差分：值、`break`、`return`、continue 形式、
    抛出时的 iterator close（自定义可迭代对象记录 `next`/`return` 的调用顺序）、不可迭代对象的
    错误类型；植入的变异能被检出；
  - big.abc 7,971 → **8,147**（regression 构建，290 s，峰值 RSS 241 MB），零回退、零文本变化；
  - 620 用例 cohort `csr118/def` 与 `csr117/def` 逐字节一致；全量 ctest 1003 项，失败 34 项，
    全部属于已知失败清单。

## await 协议：continuation 不重新加载结果，throw-mode 常量来自寄存器（2026-10-29，cc；AwaitRegionError 阻塞）

- `AwaitRegionError::kUnsupportedShape`（约 1,030 条）：`FindAwaitRegions` 要求 resume-mode 分支
  之后的那条指令是 `lda result`。es2abc 在结果寄存器能被直接消费时会省掉这次重新加载（`x += await a`、
  `f(await a, 2)`、`(await a) + b`），continuation 就成了下一条普通指令。
- 修复：continuation 在所有下游消费者中本来就是一条保留的普通指令（`retained`，并且是这个 await
  的私有入口），结果寄存器已经由 result-store 与 rejected-load 两步确定。因此去掉"continuation 必须
  是 `lda result`"这一形状要求，其余协议检查不变。
- continuation 之后 VM 累加器里仍是模式比较的结果，所以 continuation 只允许覆盖累加器，不能读取
  （`lda result` 这种原有形式满足这一点）。
- throw-mode 常量：优化构建把常量 `1` 提升进寄存器，协议里用 `lda vX; eq` 比较（凡是函数里出现
  字面量 1 的都会这样）。`FindAwaitRegions` 现在接受这种形式，前提是能证明 vX 在每条路径上都持有
  整数 1：在普通边与 resume 边（挂起会保留寄存器）上做前向必然分析，只跟踪候选寄存器（最多 63 个）
  与累加器；handler 入口和未知写入一律视为不确定。每个块的状态只会丢位，所以至多重新入队 65 次。
  经过未跟踪寄存器的拷贝链会被保守拒绝。
- 证据：
  - 新 fixture `await_continuation`（default、O0）Node 差分，包括被拒绝的 promise 与 throw-mode
    寄存器形式（`f(1, await a)`、`if (await a)` 等）；植入的变异能被检出；
  - 新单元测试 `await_throw_mode_test`：字面量形式、被证明的寄存器形式，以及反例（别的常量、
    未知寄存器、某条路径覆盖了寄存器、读取累加器的 continuation）；
  - `AwaitRegionError` 从 1,031 降到前 8 名之外。
- 本条与下一条（成员调用参数）一起验证：big.abc 7,291 → **7,971**（regression 构建，176 s，
  峰值 RSS 221 MB），已完成记录零回退；文本变化 8 条，正是上述极性错误的改正；620 用例 cohort
  `csr116/def` 与 `csr115/def` 逐字节一致；全量 ctest 1002 项，失败 34 项，全部属于已知失败清单。

## 成员调用参数中的条件值与逻辑值：裸边与仅含寄存器移动的分支（2026-10-29，cc；CallPlanError 阻塞）

- `CallPlanError::kReference`（1,323 条，其中 1,114 条是 `kCrossRegionValue`）：形如
  `o.m("k", a ?? "")`、`o.m(c ? 1 : 2)`、`o.m(a || b)` 的调用里，方法引用 `o.m` 与调用之间
  隔着一个条件区域。方法引用不能被快照（会丢失 `this`），所以必须把这个菱形折叠成实参表达式。
  现有的选择表达式机制（`FindSelectionExpressions`）已经覆盖这种情况，但要求每个分支都有
  自己的块。优化构建里不满足这一点：一个分支只是从分支指令直达 join 的裸边，或者只含一条被删除
  的寄存器移动；phi 输入是形参、更早的值或被提到函数开头的常量。
- 统一修复：
  - `SelectionRegion::evaluate` 改为可选（`keep` 本来就是可选）。条件路径遍历把裸边视为一个
    没有块、也没有操作的分支，`closed()` 只接受已经可用的输入（保留快照，或常量 leaf）。
  - 裸边分支没有块可以容纳保留的赋值语句，所以只在合并值唯一地作为未满足的成员 Reference 的
    实参时才接受。`return a ?? "x"` 等其他消费者保持原来的 if/else 形式，文本不变。
  - tree flow 在决策的条件块上消费出边时，跳过该区域自己选择的 keep/evaluate 边（随后由
    `LogicalEdges` 选择）。
  - **修复一个已有的语义错误**：`ProjectSelectionLogicals` 对没有 decision 链的条件区域固定按
    "consequent 在分支的 taken 边上"计算真值域，而发现阶段只在正向测试（`jnez` 类）时把 consequent
    放在 taken 边上；`jeqz` 类测试的 consequent 在 fallthrough 边上。于是 `x || ""` 被发布成
    `x && ""`。现在按分支谓词确定 consequent 所在的边。已提交基线里有 8 条记录发布了这种错误
    输出（如 lottie `AnimationManager`、`LayerInterface`），这次全部改正，共 53 行 `&&`→`||`。
  - 消费者只有 function_tree、tree_flow、logical_evaluation 中的几处，现在都对缺失的
    `evaluate` 加了保护；phased 选择总是有 evaluate。
- 证据：
  - 新 fixture `selection_arguments`（default、O0）Node 差分：getter 的求值顺序、`this` 绑定、
    只求值被选中的分支、实参调用先于 `??`；植入的 5 个变异都能被检出。两种构建都输出
    `$o.m($a ? 1 : 2)`、`$a || $b`、`$a ?? "high"`；
  - `joint_selection_source_test` 与 `nullish_call_values_source_test` 原先把优化构建固定为拒绝；
    现在 6 个优化构建用例改为发布，并走完整的 Node 差分与变异检查（`(x && y) || z` 在优化构建下
    暴露了上面的极性错误）；仍有 4 个精确的引用拒绝；
  - big.abc 新增 288 个输出语法检查全部通过；`kCrossRegionValue` 的引用拒绝从 1,114 降到 747。

## 默认参数：调用入口的环境存储与提升的字面量（2026-10-29，cc；DefaultBodyError 阻塞）

- `DefaultBodyError::kProof`（1,399 条）分为三个通用缺口：
  1. 箭头函数捕获 `this`/`new.target`/函数自身时，es2abc 在默认值测试之前把这些调用入口存进
     新环境。三处默认值证明（字面量 `DefaultValueProof`、cell 默认值 `CellDefaultProof`、
     cell 参数默认值）只接受形参与 receiver 的存储，callee 与 `new.target` 被拒绝（566 + 495 条）。
     统一规则：已证明的调用入口都不可变，只拒绝未证明的 VM 槽（`UnknownEntry`）。
  2. 优化构建会把常量默认值（数值、字符串、布尔、null）提到 undefined 测试之前，缺失分支只剩
     寄存器移动。`FindDefaultCandidates` 现在接受这种形式：头块中位于比较之前、唯一使用是合并
     phi 的字面量拷贝或 `ValueString`。证明侧只把这个初始化器的所在块从 arm 放宽为 header（要求
     merged 且位于比较之前），其余检查不变。环境前缀计数允许前面有被提升的字面量。
  3. 余下 272 条是调用表达式作为默认值（`p = f()` 等），需要参数表达式树支持调用，留作后续工作。
- 证据：
  - 新 fixture `entry_cell_defaults`（default、O0）Node 差分，含 `length`、`new.target`、
    `this` 捕获与提升的字符串、数值、布尔默认值，植入的变异能被检出；
  - big.abc 6,863 → **7,291**（regression 构建，147.6 s，峰值 RSS 200 MB），已完成记录零回退。
    16 条已完成记录的文本有变化，都是原先在函数体里用 if/else 处理的提升默认值，现在恢复成签名
    默认值（如 `constructor($arg0 = "MyApp", $arg1 = 65280)`），`length` 不变；
  - 620 用例 cohort `csr115/def` 与 `csr114/def` 逐字节一致；
  - 全量 ctest 999 项，失败 34 项，全部属于已知失败清单。
- 下一个最大阻塞是 `CallPlanError::kReference`（1,323 条）：方法引用 `o.m` 与调用之间隔着条件区域
  （`o.m(a ?? "x")`、`o.m(c ? 1 : 2)`、`o.m(a || b)`）。值树路由把条件值写成 if/else 加 phi 临时
  变量，而方法引用不能被快照，需要把只含表达式分支的菱形在使用处折叠成条件表达式或逻辑表达式。

## phased creator 的类成员安装（访问器等）（2026-10-29，cc；用户指定的优先阻塞 3）

- `CaptureEvaluationError::kCreation`（1,298 条）：phased creator（带 try 的函数、ArkTS
  phased 模块入口）中的类访问器（`get`/`set`、静态访问器）由 `definemethod` +
  `definegettersetterbyvalue` 在 literal buffer 之外安装。`ClassCreator::Definitions()`
  对 phased 返回空集（"no exception-port proof"），方法因此被当作普通子函数绑定后拒绝。
- 统一修复（与静态初始化器采用同一规则）：
  - 抽出共享的 `CallerExits`：op 只抛给 caller，或抛给原样转发捕获值的 handler
    （环境清理）。`FindClassInitializerCalls` 与 `FindClassDefinitions` 都使用它。
  - `FindClassDefinitions` 支持 phased 图：producer 取拷贝根；方法值的"恰好被定义消费
    一次"按拷贝传递计数；访问器缺失一侧的 `undefined` 允许经纯拷贝物化；定义与方法
    创建必须满足 caller 出口条件。
  - `ProjectClassDefinitions` 把纯拷贝视为透明（拷贝不算观察者，它的使用才算）；
    拷贝本身仍是求值 alias。
  - `PhasedClassSites::definitions` 经 `ClassCreator::Definitions()` 传给投影、phased
    求值计划与 `ResolveDefinedMemberContext`（occurrence 按原始 PC 查找）。
    `ClassCreator::FindSite` 在 phased 下按原始 PC 查找成员创建。`RootPoint` 以
    `BindExceptionCreation` 绑定 phased 成员方法。
  - 位于本地 try 内的类仍拒绝。
- 证据：
  - 新 fixture `phased_accessors`（default、O0）Node 差分（含描述符检查），植入的
    变异能被检出；
  - big.abc（regression 构建）6,457 → **6,863**（`tests/corpus/big-abc-baseline.json`，
    133.5 s，峰值 RSS 173 MB），已完成记录零回退、零文本变化，语法错误为 0；
  - 620 用例 cohort `csr114/def` 与 `csr113/def` 逐字节一致；
  - 全量 ctest 998 项，失败 34 项，全部属于已知失败清单。

## 子函数继承的模块初始化状态：提升前奏与 phased creator（2026-10-29，cc）

- 子函数对 local 模块绑定的无 guard 读取，只有在 slot 属于"创建时已初始化"集合时才认证。
  两个通用缺口，导致 `SemanticProofError::kInternalValue`：
  1. **提升前奏**：es2abc 把所有函数声明连成一段直线前奏
     （`definefunc; stmodulevar; definefunc; ...`）。先创建的函数读取后定义的函数时，
     slot 不在创建时集合里；但在第一条可能执行用户代码的指令之前，这个函数根本不可能
     被调用。
  2. **phased creator**：phased 父函数（包括 ArkTS 的 phased 模块入口）只把自身的
     entry 集合传给子函数，从不计算创建时的状态；例如 TS 的 `var`（前奏里
     `ldundefined; stmodulevar`）对模块里的类与函数始终不可见。
- 统一修复：
  - `ExceptionCreationModuleStates` 在 ExceptionFlow 上用同一个初始化求解器（所有
    弧，store 在 Commit 生效）计算每个 creation Before 点的状态，起点为 creator 自身的
    entry 集合。读取 phased 函数时计算一次，`FilePhasedFunction::InitializedModulesBefore`
    据此回答。family reader 与 `VerifyFamilyWrites` 的 inherited 边改为使用创建时集合。
  - 两个求解入口都按同一规则扩展前奏：从函数创建往后的连续段里只允许函数创建、
    module store、纯 scalar 移动与 no-op，且都不会抛向本地 handler；其中的 store 计入
    该创建的集合。
  - 修正 phased 入口 `EntryDeclarations` 的支配校验：phased 图改用
    `VerifyPhasedValueFlow` 的支配树（原来调用了只适用于 normal 图的 `VerifyValueFlow`）。
- 证据：
  - 新 fixture `module_creation_states`（phased 与 normal 两份源码，default 与 O0）Node
    差分，包括在后续赋值之前于模块求值期间调用，植入的变异能被检出；
  - `module_initialization_test` 的 BeforeStore 按前奏规则更新，并新增前奏被打断的负例；
  - big.abc 5,405 → **6,457**（+1,052；regression 构建，含 phased 前奏规则），零回退、零文本变化，
    语法错误为 0；cohort `csr113/def` 零变化；全量 CTest 997 项，失败的 34 项都在已知清单内。

## 自引用的类：后代与 phased creator（2026-10-29，cc；用户指定的优先阻塞 2）

- es2abc 为自引用的类（成员或静态成员写类名）建立类绑定的词法槽：先 class 创建，
  再 `stlexvar`，再调用静态初始化器，整段由环境清理 handler 包住。原先只有 record
  根（normal 模块入口）支持这种形态：
  - phased creator 因缺少 `ClassSelfOrder` 而拒绝（`ClassInitializerError::kFlow`，2,229 条）；
  - 后代 creator（普通函数里的类、phased 入口的类）的类体会捕获该槽，一律以
    `kClassDeferredDeclaration` 拒绝。
- 统一修复（复用已有证明，不新建机制）：
  - `ClassSelfOrder::Build` 拆成按 `ClassCreator` 的核心与 normal 专有的
    LocalAccessPlan 前缀；phased creator 只发布 store 证书。receiver、callee 与
    store 的值都按 `CopyRoot` 比较。`FindClassSelfStores` 对 phased 图使用
    `VerifyPhasedCellPlan`。
  - `family_file` 为 phased creator 构建 self order（`PhasedSelfOrder`），经
    `ClassCreator::SelfOrder()` 传给投影与 phased 求值计划。
  - 类体 root capture 中的 deferred 声明，像普通子函数一样交给创建它的 family 成员
    （`MarkDeferredCells`），由该成员声明（与 record 根的做法相同）。因此删去后代
    路径的 `kClassDeferredDeclaration` 拒绝。
- 证据：
  - 新 fixture `self_classes`（函数与 phased 入口两份源码，default 与 O0）Node 差分，
    植入的变异能被检出；
  - `class_deferred` 的 `loop` 与 `creator_classes` 的 `deferred` 由拒绝变为完整，分别
    经 3 种模式的 oracle 和运行结果验证，测试预期随之更新；
  - big.abc 4,553 → **5,405**（+852），零回退、零文本变化，语法错误为 0；
  - cohort `csr112/def` 零变化；全量 CTest 996 项，失败的 34 项都在已知清单内。
- 剩余：静态初始化器自身读取类（`static y = A.x`）或捕获外层变量时，需要 class-inner
  初始化器的 phased 路线（`SemanticProofError::kInternalValue`）。

## 模块顶层的 `this` 与 `new.target`（2026-10-29，cc；用户指定的优先阻塞）

- big.abc 中约 2,948 条在打印阶段失败（`TreePrintError::kUnsupportedContext`）。ArkTS
  页面模块的入口把自身的 `this`（a2）和 `new.target`（a1）存进词法槽，供箭头函数
  使用；printer 在模块体中对这两者一律拒绝。
- 运行时依据：ES module 入口由 `SourceTextModule::Evaluate` 以
  `NewRuntimeCallInfo(func, undefined, undefined, …)` 调用（js_module_source_text.cpp:339），
  `this` 与 new.target 都是 undefined；模块代码是 strict，标准语义下顶层 `this` 同样是
  undefined。因此：
  - 模块体打印 `this`：精确等价；
  - 模块体中的 new.target 打印为 `(void 0)`：精确值（模块顶层写 `new.target` 是语法
    错误）。
  - script/CommonJS 体的 `this` 绑定不同，仍然拒绝。
- 当前 pinned es2abc 不允许在模块顶层箭头里写 `new.target`，所以 new.target 形式由
  unit test（`module_family_print_test`）覆盖；`this` 由新 fixture `module_this`
  （default、O0，含顶层 try）的 Node 差分覆盖，植入的变异能被检出。
- big.abc：1,608 → **4,553**（+2,945），零回退、零文本变化，语法错误为 0；cohort `csr111/def` 零变化；全量 CTest 995 项，失败的 34 项都在已知清单内。

## guard 前带寄存器拷贝的模块读取：创建时已初始化的前提（2026-10-29，cc）

- 子函数从父函数继承"创建时已初始化"的 local 模块 slot。这类 load 原本以 `kInitialized`
  直接认证，只排除"紧邻 guard"的情形。但 es2abc 常生成
  `ldlocalmodulevar; sta vN; throw.undefinedifholewithname`：中间的拷贝让 guard 不再
  紧邻，load 被当作已初始化，guard 变成孤立 op，在求值阶段以
  `EvaluationShapeError::kMissingShape` 拒绝（big.abc 3,517 条）。
- 统一 helper `GuardedAfterCopies`（`hole_guard.h`）跳过纯的 acc→寄存器拷贝，与 normal
  路线、exception 路线的 module guard 配对规则一致。三处共用：normal 子函数
  （`function_input`）、phased 子函数（`phased_function_file`）、phased 入口
  （`ProveEntryModuleLoads`）。把 load 判为有 guard 只会撤销"已初始化"前提，然后由
  guard 配对证明或拒绝，因此判断偏宽也是安全的。
- 基线脚本同时统计打印阶段拒绝的 `source_causes`（之前显示为 "none"）。
- 证据：
  - fixture `module_guard_copies`（default、O0）Node 差分；committed 构建拒绝其 default 版本；
  - `isa_recovery` 的 `module-sendable-local-default` 由拒绝变为完整，Node oracle 通过；
  - cohort `csr109/def` 零变化；全量 CTest 994 项，除上述 fixture 外没有新失败；
  - big.abc 1,535 → **1,608**（+73），零回退、零文本变化，语法错误为 0。新的主要原因之一
    是打印阶段的 `TreePrintError::kUnsupportedContext`（2,913 条，箭头函数捕获模块级
    `this`）。

## 函数提升后写入模块绑定（2026-10-29，cc）

- 被提升的函数（`export function setX(v) { x = v; }`）在 `let x` 初始化之前就已创建，
  所以写入的 slot 不在创建时的已初始化集合里，原先一律以
  `ModuleAliasError::kInitialization` 拒绝。big.abc 中有 2,489 条记录卡在这里。
- es2abc 在写入前会先显式检查 TDZ：`ldlocalmodulevar` + `throw.undefinedifholewithname`，
  然后才 `stmodulevar`。统一规则：若一次写入在所有路径上紧接着的前驱效果
  （`EffectOrder::before`）是同一 local slot 的 Hole guard，就是对已初始化绑定的普通
  赋值。slot 一旦初始化就不会再变回 Hole，guard 与 store 之间又没有其他效果，因此
  原生的 `x = v`（在赋值时检查 TDZ）与之等价。每个方法只建一次效果序。
- 证据：
  - fixture `guarded_module_writes`（default、O0）Node 差分：初始化之前调用触发 TDZ，
    之后的赋值都正确，植入的变异能被检出；
  - cohort `csr108/def` 零变化；
  - 同一提交还把 phased 模块入口的 family 构建接入 module scope：`BuildFileFamilyTrees`
    接受 `GlobalScope`，后代类读取模块变量时需要它。原先 2,917 条
    `kClassPreparationInput` 就源于缺少它；`descendant_derived` 增加 `captured` 源码覆盖；
  - big.abc 1,527 → **1,535**，零回退、零文本变化；
  - 全量 CTest：993 项，失败的 34 项都在已知清单内。

## 后代与 phased creator 中的派生类（2026-10-29，cc）

- `descendant_classes` 原先对后代 creator 中的派生类（`extends`）一律拒绝
  （`kClassHeritage`），phased 模块入口里的类也走这条路径。family tree 本来就对每个
  成员运行 `ProjectDerivedConstructor`，TreeFlow 与 RecoveryFlow 也照常校验，因此
  删除这一刀切的拒绝即可。证明责任仍在原有的派生构造证明与校验器里。
- `class extends Base {}`（参数作 heritage，隐式构造）现在停在隐式构造的 entry ABI
  （`FunctionAbiError::kEntry`），`descendant_class_refusals` 的预期随之更新。
- 新发现的独立缺口（未修复）：模块入口有真实 try 时，若模块级类被子函数捕获，会报
  `FamilyEnclosureError::kMissingContext`；这一点 committed 构建同样存在。
- 证据：
  - fixture `descendant_derived`（后代 creator 与 phased 入口两份源码，default 与 O0）
    Node 差分各 9 个用例（原型链、字段、方法、base 构造抛异常），植入的变异能被检出；
  - cohort `csr107/def` 零变化；
  - big.abc 完成 1,522 → **1,527**，零回退、零文本变化，语法错误为 0；
  - 全量 CTest：992 项，失败的 34 项都在已知清单内。

## 待用户决定：箭头函数内的 `super()`（2026-10-29，cc 调查）

- `SUPERCALLARROWRANGE`（及其 wide 形式）是 Unmeasured。运行时
  （interpreter-inl.cpp:3629，`GetNewTarget(sp)`）取的是箭头函数自身帧中的
  new.target，普通调用时为 `undefined`。因此会走 `RuntimeSuperCall`
  （runtime_stubs-inl.h:2779），以 `Construct(superFunc, newTarget = undefined)`
  构造，实例的原型是 `B.prototype`。标准 JS 则使用外层构造函数的 new.target（`D`）。
- 反编译成 `() => super(...)` 在 Ark 上可以按原指令往返编译，但在标准引擎上可观察到
  原型不同。这属于新的 source premise，需要用户批准后才能实现；在此之前继续拒绝
  （`DerivedProjectionError::kProtocol`）。

## 对象字面量的 computed key 与 index key（2026-10-29，cc）

- `{[k]: v}` 由 es2abc 编译为 `DEFINEFIELDBYVALUE`：先求 v，在 define 时才把 k 转为
  属性键；源码语义则是先转换 k、再求 v。数字键（`{0: x}` 在 computed key 之后）
  使用 `DEFINEFIELDBYINDEX`。原先只有带 name setting 的 computed 写入
  （premise 管控）能进入字面量，因此 `{[k]: 1}` 都被拒绝。
- 统一规则：`IsComputedLiteralDefinition` 涵盖 name-setting store 与 define-field
  两种形式。define-field 只有在 key 与 value 都在分配之前求出（或是常量）时才作为
  字面量成员，这样两种求值顺序之间没有任何效果，等价性是精确的，不需要新 premise。
  `{[k]: g()}` 仍然拒绝（kDefinition）。`TreeOperands` 与 `TreeStructure`
  按相同规则独立校验。
- 新 fixture `long_forms/callable_names`（`--enable-callable-name`，API 24）
  覆盖 `CALLTHIS0..3WITHNAME` 与 `CALLTHISRANGEWITHNAME`。
- 证据：
  - fixture `computed_literals`（default、O0）Node 差分 24 个用例（含会记录日志或
    抛异常的 toString key、symbol），植入的变异能被检出；
  - `isa_object_proto` 的 `['__proto__']` 拒绝原因从 kMissingShape 推进到
    kLiteralRhsAvailability；
  - cohort `csr106/def` 零变化；big.abc 1,522 条，零状态变化、零文本变化；
  - 全量 CTest：991 项，失败的 34 项都在已知清单内。
- ISA 台账：**227 verified / 16 unverified / 61 unmeasured / 28 non-executable**
  （新增 `CALLTHISRANGEWITHNAME`、`CALLRUNTIME_DEFINEFIELDBYINDEX`）。

## phased creator 的静态字段（第一步，2026-10-29，cc）

- 方案改为只读的 `CopyRoot` 查询（B）。A 会编辑 phased 图，破坏 import 对应校验。
- phased creator（含 phased 模块入口）现在可以投影没有自引用的类静态字段：
  - creation 与 call 只能抛给 caller，或抛给只做原样转发的 cleanup handler；
  - 识别、投影与求值都按拷贝根比较身份。
  详见 [phased-class-members.md](phased-class-members.md)。
- 证据：
  - fixture `phased_static_fields`（default、O0）Node 差分通过；
  - cohort `csr105/def` 零变化；big.abc 1,522 条，无回退；
  - 相关 181 项 CTest 中，失败的都在已知清单内。
- 剩余：big.abc 中 4,342 条是自引用的类，需要把 class-self 证明接入 phased creator。

## ISA：长跳转、debugger 与宽命名词法环境（2026-10-29，cc）

- 新 fixture `long_forms`：同一份 pinned es2abc 构建三份源码。
  - `debugger`（`--debug-info` 时保留 `DEBUGGER`）；
  - 300 个被捕获的 `let`（`--debug-info` 时生成 `WIDE_NEWLEXENVWITHNAME` 和宽 LD/STLEXVAR）；
  - 超过 32 KiB 的循环体（`JMP_IMM32`/`JEQZ_IMM32`）。
- Node 差分 harness `long_forms.mjs` 用记录型 Proxy 比较返回值，以及属性读取、调用
  （含 ToPrimitive）的顺序。改动参数或常量的变异都能被检出。
- 台账重新生成：**225 verified / 18 unverified / 61 unmeasured / 28 non-executable**
  （之前 222/21/61/28）。`isa-coverage.md` 换为本次生成的版本（原表停留在 10-22）。
- 观察：同类循环体到 1,400 条语句时，记录在 enclosure 阶段触发 memory_limit（RSS 仅
  64 MB）。这是预算限制而不是语义问题，单独跟进。
- 剩余 unmeasured 中，非 deprecated 部分需要真正的功能：私有字段（5 个 opcode）、
  `for await`、箭头函数内的 super 调用、computed class field、sendable env、
  hot-patch 变量。deprecated 变体只出现在旧 profile 的语料中。

## try 内带寄存器拷贝的 import 读取；嵌套 catch 的 handler 范围（2026-10-29，cc）

- **根因**：big.abc 中 4,419 条 `ExceptionInputError::kInternalValue` 抽样全部是
  同一形态。es2abc 对 import 读取生成 `ldexternalmodulevar`（以及 lazy、local 形式），
  随后 `sta vN`，再执行 `throw.undefinedifholewithname`。normal 路线早已接受 load 与
  guard 之间只隔纯寄存器拷贝的配对（`CopyOnlyModuleGuardInterval`），但 exception
  路线的 `ProveExceptionModules` 要求两者严格相邻，因此 try 内的每个 import 读取都会被拒。
- **统一修复**：exception 路线采用与 normal 路线相同的规则，不新增机制。
  - `ProveExceptionModules` 允许 load 与 guard 之间隔着不会抛出的 acc→寄存器拷贝，
    每一步都是单入口的 fallthrough。fact 中记录 guard 指令，phased lowering 不再假设
    guard 就是 `site+1`。
  - **本地 catch 的可观察性**：guard 抛出时，拷贝目标寄存器里是 Hole，而源码中的赋值
    根本没有执行。所以只有当拷贝值在 guard 的异常弧上不是任何 phi 的输入（pruned SSA
    下即为 dead）时才认证。实现上先对 phi 输入建一次有序索引，复杂度 O(P log P)。
    caller 出口则会丢弃整个帧，不受此限制。
  - 求值阶段：`VerifyModulePhaseOrder` 与 `VerifyModuleCatchCopies` 沿
    `GuardChain`（read → 拷贝 → guard 的单边 phase 块链）检查，链上的任何 normal 边
    都不允许放置 phi 拷贝。`PureCopies` 从 `CopyOnlyModuleGuardInterval` 中拆出，
    两条路线共用。
- **嵌套 catch 的 handler 范围**（修正上一条的推断规则）：handler 起点自身代码里
  开始的 try 是嵌套在该 handler 中的，它的 catch 只能经异常弧到达，现在也计入外层
  handler 的范围。原规则会把 `catch { try {…} catch {…} }` 判为 kCrossingScopes，
  导致 lottie `markerParser` 由完整退为拒绝。上一条记录的 1,460 测于这条规则的
  最终修改之前，没有覆盖这一回退。
- **证据**：
  - `exception_module_copies_test`：caller 出口与 dead 拷贝获得认证，handler 读取拷贝
    寄存器时拒绝；
  - `handler_extent_test` 新增嵌套 catch 用例，推断结果等于记录的范围；
  - 新 fixture `guarded_imports`（default 与 O0）：Node 差分 4 个场景，覆盖 call、
    别名、算术与 new，植入的变异能被检出；
  - cohort `csr103/def` 对 `csr101/def`：620/1007，零状态变化，零文本变化；
  - 相关 CTest（module/guard/exception/phased 共 209 项）中，失败的都在已知清单内。
- **big.abc**（commit 前当前树）：完成数 1,460 → **1,522**，部分 83 → 1，拒绝
  12,396；语法错误为 0；耗时 54.8 s，峰值 RSS 171 MB。两次都完整的记录零文本变化，
  没有完整 → 拒绝的记录。
  - 35 条部分输出变为拒绝：它们被省略的成员原本卡在 input gap，这是唯一可省略的
    原因类型；现在越过 input 后，停在之后的真实缺口（kNormalEntry、控制流
    多出口等）。这些原因在其他 558 条记录里本来就是整条拒绝。省略策略保持不变，
    没有扩大为"任意失败都可省略"。
- **剩余阻塞**：
  - `CreationContextError::kKind`（4,342），即 phased creator 中类的
    static_initializer；
  - FamilyCreationCheck:17 / :13（2,233 / 1,480）；
  - 未加 guard 的 local module 读取（749）；
  - kNormalEntry（558）。

## 模块入口 try/catch 与 code_size 0 handler（2026-10-28，cc）

big.abc 的拒绝原因中有 88% 来自同一根因：模块入口 `func_main_0` 含有真实的顶层
try/catch。按设计 [phased-module-entry.md](phased-module-entry.md) 分两部分交付，
都是扩展现有 owner，没有新增并行机制。

- **模块入口走 phased 路线**
  - **选路**：`OnlyEnvironmentCleanupHandlers` 对 handler 做结构分类，由环境清理
    owner 负责。全部是环境清理 handler 时继续走 record 路线，输出字节不变；
    否则以 `EntryTreeContext` 作为 family root，像普通 phased creator 一样构建。
  - **模块绑定的声明与访问**：
    - 入口自有的 local 绑定由 entry 声明（`local` 加 mutable `let`）；子成员
      仍只能引用这些绑定，`VerifyModuleAliasTree` 的 entry 模式按此独立校验。
    - 首次写入的判定与 record 路线一致：根语句序列中每个 slot 的首个 store 作为
      声明，其余 store 必须被它支配。
    - local load 的初始化事实由新增的 `ProveEntryModuleLoads` 在 ExceptionFlow 上
      证明：store 在 Commit 生效，异常弧从 Before 节点出发，因此 catch 及其后的
      汇合点看到的是抛出前的状态。`VerifyFamilyWrites` 会独立重算并要求完全一致。
  - **记录装配**：模块名、导出别名等元数据前移，两条路线共用。phased 分支复核
    inventory（每个 local slot 恰好声明一次）、globals 与 destination。
- **code_size 0 的 catch handler**：新编译器常把 handler 的 code_size 记为 0，而
  解释器本来就只使用 handler 起点。handler 的范围改为：从 handler 起点出发、只沿
  非异常弧可达、且不进入正常可达代码（汇合点）的指令，范围终止于其中最后一条。
  - 以 throw 或 return 结束的 handler 就此终止，其后的兄弟 handler 不会被并入；
    第一版按"下一个汇合点"截断，会把兄弟 handler 并入，已由 fixture 的
    kCrossingScopes 暴露并修正。
  - 起点本身就是汇合点时，即为空 catch `[b, b)`。
  - 零长度的受保护范围不保护任何指令，因此只能作为 inactive region 接受；
    若它仍是活动 region，则保留 kHandlerShape 拒绝。
- **测试**：五个原先钉住 kHandlerShape 拒绝的测试，现在让 default 构建跑完整
  oracle：
  - `inactive_regions`、`capture_scope`、`native_member_updates` 的
    catches-default，以及 `exception_throw_domain` 的 handler：完整 oracle，
    其中 `capture_scope` 与 `exception_throw_domain` 还包含变异检出。
  - 其余三个优化后的 for-of 布局，以及 `guarded_reference_transports`，现在停在
    下一个真实缺口：kNormalEntry 与 CallReferenceError。
- **证据**：
  - 新 fixture `module_entry_try`：Node 差分 4 个场景，植入的变异能被检出；
  - `handler_extent_test`：推断结果与记录的范围一致，覆盖空 catch 和延伸到代码末尾两种情形；
  - source-regression 65/65；
  - cohort `csr100/def` 对 `csr98/def`：620/1007，零状态变化，零文本变化；
  - big.abc 完成数 1,176 → 1,460，语法错误为 0；耗时 50 s，峰值 RSS 160 MB。
- **剩余阻塞**（big.abc 新的主要原因）：
  - ExceptionInputError::kInternalValue（4,419）；
  - phased creator 中带静态字段的 class，其 static_initializer 报 `CreationContextError::kKind`（3,212）；
  - FamilyCreationCheck:13（1,222）；
  - 模块顶层 `this` 被箭头函数捕获（打印阶段 kUnsupportedContext，record 路线同样拒绝）；
  - catch 内带选择的成员调用（CallReferenceError::kCrossRegionValue）。

## 可读性：尾部 continue 与 return void 0（2026-10-28，cc）

- `ReadableStatements` 新增 `omit_continues`：自身循环体尾部位置的 `continue`
  省略。沿块与未投影的 if 分支下探，不进入 try 或 switch。尾部 `continue` 与
  落到循环体末尾等价，都会执行 update 或 test 后进入下一轮。省略后 if 分支变空时，
  沿用已有的 kInvert/kDropElse 改写。
- `ElidedUndefinedReturn`：`return void 0;` 打印为 `return;`。async generator
  不适用，因为 `return expr` 会执行 Await(expr)，比 `return;` 多一个 job；
  `tail_completions` 的 job 顺序测试捕获了这一差异，现已排除。printer、位置测试与
  `instruction_positions` 共用这一条规则。
- cohort：24 个文件共 88 处 `continue;` 被移除，8 处 if 反转（取反准确）；115 个文件
  共 469 处 `return void 0;` 变为 `return;`；零状态变化。

## 测试耗时治理：整应用差分按内容缓存（2026-10-28，cc）

- **测量**：全量 CTest 983 项，共 4,755 s。其中 16 项超过 60 s，合计占 75%。
  shopping 导航图的 4 个 shard 单项约 9 min，均为 RUN_SERIAL，合计占 45%。
  该图的 26,580 个用例中有 95.6% 是 fault 注入；每个用例都要分别对 reference
  与 emitted 完整重放约 29.7k 个事件。
- **A 结果缓存**：新增 `tests/integration/result_cache.mjs`，navigation_graph 与
  community_graph 两个 harness 都改为经它运行，并用于这 9 个整应用测试。
  - 缓存键为 SHA-256，覆盖 emitted 源码、paired reference、用例参数、
    `tests/integration/*.mjs` 的全部内容以及 Node 版本，任何一项变化都会失效。
  - 每次运行仍执行导出与完整性断言，缓存只省掉对未变输入的运行期差分重放，
    且只记录通过的结论。
  - 需要强制重算时设置 `ABCD_TEST_CACHE=off`。
  - 实测：9 项冷启动约 22 min（并行），热启动 4.9 s。
- **C 标签**：上述 9 项打 `corpus-graph` 标签。快速评审用 `-LE corpus-graph`；
  提交前仍跑全量，未变的输入直接命中缓存。
- **B 已撤回**：取消 shopping shard 的 RUN_SERIAL 后，4 个 shard 并行占满 10 核，
  minigame 与 community 的 worker 因此超出 60 s 上限（单独重跑均通过）。
  RUN_SERIAL 保留，原因已写入 CMake 注释。
- **未做 D**：缩减 fault 值域的笛卡尔积会改变测试设计，需要用户另行决定。

## 第 620 条：在现有 owner 内统一规则，不新增机制（2026-10-28，cc）

- **结果**：o32 service（58223）由 partial 变为完整，cohort 达到 **620/1007**；
  零回退，零状态或 omission 变化。
- **改动**（9 个生产文件，+65/−20，没有新增 owner、证书、retry 或 Error 枚举）：
  1. **异常拷贝的唯一解释**：`exception_copies.h` 新增 `ProtocolConsumedCopy` 和
     `StagedCopyCount`。selection 发现与 corridor 的 `HasCatchCopies`/`SameCatch`
     原先读原始 bundle 计数，把已被 for-of 协议消费的拷贝误当作可执行暂存（这是
     pc 2208 的根因）。另外 8 处内联的重复判定一并改为调用这两个函数。
  2. **受保护分支的同一条 Commit 规则**：builder 的 `EmitDecisionBlock` 与
     `EmitBlock` 共用 `BranchCommitAdmissible`（允许 kRoot 或 kLogicalValue）；
     TreeFlow 的决策路径用同一条规则复核。修复前，受保护区域内带值的 `&&`
     嵌在 `||` 决策里时，只有 decision 路径拒绝。
  3. **不可抛出的 selection-arm 根**：`SameCatch` 补上"消费者不可抛出、结果只流向
     phi"的情形。此时消费者自身就是执行根；若抛出点无需暂存，且两者按序位于同一
     无拷贝 fallthrough corridor，则分派不变。纯中间节点仍沿用"证据来自最终执行根"
     的规则。只放宽到 phi 根，是 cohort 验证后的收窄：不加 phi 根限制时，
     有 5 条记录回退。
  4. **TreeFlow 映射一致**：校验 condition blocks 时改经 `SourceBlock`
     映射投影控制单元，与 builder 一致（原来误用控制节点的原始 block 号）。
- **证据**：
  - source-regression 65/65；
  - 新 fixture `protected_conditions`：5 个导出，215 个 Node 差分用例；
    植入的重排变体能被检出；
  - cohort `csr96/def` 对 `csr94/def`：619→620，零回退，零状态或 omission 变化；
  - 7 条完整记录文本变化，逐条核对为语义等价：消除临时变量，
    读取与调用的次数和顺序都不变；`p ? a : p` 与 `p && a` 等值。
- **对照审计原则**：Codex 未合入的方案为同一问题新建 owner 加 retry，约千行；
  本次只修正现有 owner 之间解释不一致的地方。

## 统一方案审计：停用 Codex，cc 独立推进（2026-10-28）

- 用户决定停止 Codex，由 cc 独立完成剩余工作，并把"不过度设计、方案统一贯通、
  不针对样本一对一处理"列为常设原则。审计结论与执行计划见
  [unified-design-audit.md](unified-design-audit.md)。
- 样本特例检查：`src/`、`include/`、`tools/` 中没有样本名、方法号、记录号，
  也没有 pc 字面量准入。
- 过度设计：存在 5 条由类型化拒绝触发的重试路线。其中 3 条（completion ports、
  iterator continuation、single-pass）是同一个迭代器激活对象的不同属性，
  计划聚合为 `IteratorActivation`。异常拷贝的解释同样计划统一。
- Codex 未完成的 projected-snapshots WIP 不合入，已归档于
  `build/review/codex/snap-wip/`。第 620 条将在现有的 `exception_copy_emission`
  owner 内修复，不新增机制。
- 当前 cohort：619/1007，o32 service 为 partial（只缺 m60551）。

## Certified single-pass iterator scopes (2026-10-28)

- **Review fix: monotone partial publication.** The initial B comparison checked
  only complete sources and missed service's partial-to-refused downgrade. That
  was a regression; the earlier complete-only acceptance claim is withdrawn. The phased
  owner now retains the actual earlier typed, independently omittable refusal.
  A later member-local tree refusal can publish that same omission with a
  separate `later_failure` cause/location/reference chain. Resource/work failures
  remain terminal. Immediate and split preparation costs are charged once.
  Prepared owner IDs remain reserved and independently checked; no failed tree, fabricated body or
  receipt is published. Service's 40,760-byte partial source is byte-identical
  to `csr93/def`, omitting only m60551, with the later original2208/working1512
  failure retained as diagnostic evidence. New comparator checks every record
  state, published partial text and omitted-member sets; its red check catches
  the pre-fix downgrade. Final validation receipts are under
  `build/single-pass/partial-fix/`.
- Added a logical `ForOfScope` alternative for iterator activations without a
  reachable repeat. Natural `LoopForest`/`LoopId`, physical CFG/SSA and exception
  ownership are unchanged. Legacy missing-natural-loop/borrowed-header witnesses
  select the bounded retry; a bare `kAdvance`/`kEntry` never does. Acquisition,
  value Commit, exhaustion, body exit cuts, protection and logical iterator
  parents are independently reconstructed. No new source premise was added.
- Control owns lexical placement; native `ForOfStmt`/break, capture lifecycle,
  evaluation, operands/origins, tree flow and OriginalFlow/RecoveryFlow share the
  same view. Recovery checks actual native flow for unreachable implicit repeat;
  existing completion ports retain close order, priority and zero extra closes.
- The new pinned O0 fixture passes 6,246 Node comparisons, and the promoted
  completion-ports single-iteration case adds 598 comparisons. Mutation and
  register/copy/block invariance checks pass. Fixed-K scaling at
  100/200/201/400/800 padding covers the 200/201 boundary with linear retained
  proof storage and bounded N log N charged work.
- Service m60551 passes both original452/1307 scopes and reaches a separate
  member Reference failure at original2208/working1512 (callee read2132):
  `CallPlanError4 / CallReferenceError1 / TemporaryReason4`. This catch-argument
  ownership gap is outside this increment. Partial publication is retained using
  the earlier omission witness, and the later refusal is additional evidence.
  The original single-pass mechanism is not widened to admit the call.
- Nested unconditional returns that fail the older close-entry continuation
  owner remain an exact negative, before placement activation. Unsupported
  `for await` and unrelated multi-exit user tries keep their typed refusals.
  Three stale integration expectations are updated to native completion plus
  differential or exact-refusal oracles; capture/mutation/raw close checks stay.
- Review-fix required targets and the full Debug build pass. Source-regression
  passes **65/65** (103.48 s), the related/changed-expectation sweep **42/42**
  (193.16 s), including class owner/omission mutation checks and the refreshed
  service partial/CLI oracle. Direct single-pass and completion-port Node tests
  pass **6,246 / 7,176** comparisons; geometric scaling passes (19.46 s).
- The new all-status comparison covers **40 inputs / 1,007 records** against
  read-only `csr93/def`: **619 complete / 1 partial / 387 no-module** before and
  after, zero status changes/downgrades, zero omitted-member-set changes, zero
  complete or partial text changes. It checks **3,606,050 complete bytes plus
  40,760 partial bytes**. The sole diagnostic change is service's additional
  later failure. CLI peak RSS is **47,054,848 bytes**; input hashes are checked
  before and after. The earlier complete-only comparison was insufficient and
  is not used as evidence of monotone publication.
- ISA ledger remains **222 verified / 21 unverified / 61 unmeasured / 28
  non-executable** over **1,169 inputs / 55 producers**, with zero needs-decision
  or unsupported-premise-free classifications. Full Debug CTest completes
  **949 passed / 34 known failures out of 983** in **3,724.10 s**: zero newly
  failing or newly passing existing tests, no missing/skipped tests. The raw exit8 is the unchanged34-test baseline
  failure set, verified independently in `ctest-comparison.json`. These final
  receipts replace the prior incomplete/overlaid validation.
- Next call blocker is design-only: raw protocol-consumed copy counts are still
  treated as executable catch staging. Original dispatch is the same enclosing
  iterator handler2443 for read2132 and call2208, both inside the user catch.
  The minimal sync/async for-of + catch logger + later break reproducers fail
  with the same exact reference chain. Proposed shared effective snapshots and
  rechecked protocol coverage are in
  [projected-call-snapshots.md](projected-call-snapshots.md); no admission was
  implemented and no new premise is proposed.
- Iterator-only OriginalFlow evidence is now cold, prepaid when present, and
  value-copy isolated. This fixes the observed nested-800 class stage-budget
  regression without raising its64MiB limit or deleting a proof. The unchanged
  class scale and fixture-support tests pass in the final two-worker full suite.
  Exploratory overlapping-build validation was invalidated, not counted. Final
  receipts and complete file/line inventory are in
  `build/single-pass/partial-fix/`.


Design: [single-pass-iterators.md](single-pass-iterators.md).

## Certified iterator exhaustion continuation (2026-10-28)

- Added source-control-owned `IteratorContinuationProof`, activated only after
  the real typed orphan-expression census and a sealed close-boundary proof of
  a misplaced exhaustion continuation. The exhausted edge's lexical follow is
  constrained outside the native loop. Physical CFG/SSA, close ownership,
  exception ports and the strict census stay unchanged. No source premise was
  added; acyclic/headerless native iterator placement remains deferred.
- One owned phased retry rebuilds control, evaluation and syntax together. ABI,
  captures, operands/origins, tree flow and recovery use that same view. Fresh
  control/operand/origin checks derive the certificate independently; immutable
  original close/copy/protection facts and actual native completion actions are
  rechecked by recovery. Failed retries retain the typed census witness and
  `ForOfPlacementError` cause. Original and retry peak storage/work are charged.
- The pinned O0 fixture passes **3,997 Node comparisons** across seven exports:
  effectful exhaustion, conditional return subtrees, captures, throwing
  getters/coercions and close-priority/identity observations. Certificate
  mutations and coherent register/copy/block variants cover the refusal and
  invariance obligations. The 100/200/201/400/800 growth test passes, with fixed
  protocol count; it is not a dense-product scaling claim.
- Required build targets and the complete Debug build pass; the final
  source-regression label passes **65/65** in **222.54 s**; the related sweep
  passes **33/33** in **192.82 s**. ISA totals stay **222 verified / 21
  unverified / 61 unmeasured / 28 non-executable**, over **1,165** inputs and
  **54** oracle producers. Full Debug CTest finishes **943 pass / 34 known
  failures out of 977** in **3,171.03 s**: zero newly failing, zero changed
  existing statuses, six new passing tests, no skipped or missing tests.
  Final receipts are in `build/iter-continuation/acceptance.md`.
- All **40** no-flag cohort inputs compare against read-only `csr92/def`:
  **618 → 619 / 1007**, zero regressions and zero text changes over **3,601,791**
  existing complete-source bytes. The only new completion is **o32/42397
  DataDriver**, including m42798. Other typed failures are identical. CLI peak
  RSS is **49,004,544 bytes**. Input hashes were checked before and after.
- Service remains partial at m60551's acyclic inner iterator, protocol location
  **original452 / working428**, with CompletionPortError9 /
  ForOfIterationError3 and the unchanged original313 multi-exit witness.
  Increment B is not included. The stale `for_in_evaluation` DataDriver refusal
  assertion now requires exact complete CLI/source correspondence; its raw
  bypass/validation edge oracle and all other assertions remain.
- Design: [iterator-continuation.md](iterator-continuation.md). Raw build/test,
  cohort and ledger evidence lives under `build/iter-continuation/`.

## Verified iterator completion ports (2026-10-27)

- Added a legacy-first `completion_ports` fact owner and independent verifier.
  The actual typed `kMultipleExits` region/two-exit witness is replayed and
  retained. Original cut edges, pending SSA payloads/copies/phis, protection
  contexts, activation gates, distinct bypass/validation resumes and complete
  transition coverage compose the existing close proofs. Other protocols'
  wrappers are never inferred from overlapping intervals. No source premise,
  for-await support or new array-pattern form was added.
- Persistent closed-iterator contexts and memoized raw/native routes prove
  inside-out order and zero extra closes on closed-handler re-entry. Internally
  caught errors become pending only at the proven priority selection. One native
  return stays at its initiating action. Close/ownership/control, evaluation,
  operands/origins, tree flow and recovery independently check the evidence.
  A shared instruction-range index avoids scanning all members per protected
  range. Live iterable and return outputs remain ordinary source observations.
- The pinned O0 fixture passes **6,578 Node comparisons** over eleven exports,
  plus three exact typed negatives. Certificate mutations cover activation,
  original edges, payloads, guards, protection, routes, range/port coverage and
  limits. Register/copy/block invariance and 200/201/geometric growth pass.
  Unrelated multi-exit user tries retain refusal. Omission diagnostics retain
  trivial records through typed indexes into separately budgeted cause owners.
- The original goal methods advance, but neither whole record is complete.
  DataDriver m42717/m42744 pass; **m42798 getSuiteStress** next hits the legacy
  AST ownership census (orphan expression59, original **pc542**; published
  FunctionTreeError9 / TreeSemanticError0 / TreeFlowError1 / TreeObligation10).
  Service m60551 passes the original313 completion-port gap, then keeps a partial
  omission for an **acyclic inner iterator at original452 / working428**:
  CompletionPortError::kTarget9 / ForOfIterationError::kAdvance3. The old region8
  witness, continuations340/363 and ordinary user try [434,2118) remain intact.
  General AST ownership and acyclic-loop source placement are separate follow-ups;
  no special-case implementation was added for either.
- Final required make targets and the full Debug build pass; source-regression
  passes **65/65** in **120.57 s**, and the related sweep passes **26/26**. The
  direct fixture and scaling reruns pass. All **40** no-flag inputs
  compare against read-only `csr91/def`: **618 → 618 / 1007**, zero regressions,
  zero text changes over **3,601,791** existing complete-source bytes, and no newly
  complete records. Only the two target failure diagnostics change. CLI peak RSS
  was **50,298,880 bytes** in the last binary sweep
  (`cohort-accepted/comparison.json`). Final ISA ledger totals remain
  **222 verified / 21 unverified / 61 unmeasured / 28 non-executable**, with
  1,163 measured inputs and 53 oracle producers.
- The guarded-catch combined negative now passes close ownership and reaches
  TreeFlowError::kPlacement4. Its exact four-cause refusal expectation was
  updated; all other oracles remain. Two integration expectations now include
  the precise ForOfIterationError3 cause; the for-in CLI integration pins the
  new m42798 leaf and separately retains the old raw bypass/validation targets.
  All three exact reruns pass. Charged work for 100/200/201/400/800
  added instructions is **72730274 / 92786122 / 92986674 / 142953642 /
  229728906**, within the N log N bound (fixed port incidence count).
- Full Debug CTest completed **971** cases in **3174.56 s**: initially **38**
  failures (the known 34, three stale diagnostic assertions, and an empty-
  diagnostic community worker failure). The three exact assertion refreshes
  pass; community ability passes an unchanged isolated rerun in **206.86 s**.
  The reconciled result is **937 pass / 34 persistent**, zero newly failing
  and zero newly passing existing tests. No community harness assertion or
  worker limit was relaxed. All four new registrations pass. Raw sweep and
  rerun receipts, not a claim that the initial full command passed, are kept in
  `ctest-full.xml`, `ctest-expectation-rerun.xml`, `ctest-community-rerun.xml`
  and `ctest-comparison.json`.
- Design, costs and typed gaps: [completion-ports.md](completion-ports.md).
  Logs and own cohort output: `build/completion-ports/`; `build/review`, samples
  and input ABCs are untouched. No commit or push.

## Certified environment renewal: body reset (2026-10-27)

- Added the sparse environment-token/correspondence owner and an independent
  verifier. Physical allocation IDs stay distinct. Slot snapshots, original
  phi edges, actual parent tokens, copy corridors, initialization Commits,
  captures and exceptional coverage are retained in one certificate. The
  ordinary environment agreement solver and ancestry index are unchanged.
- The new route activates only on typed `kEnvironment` / `kAmbiguousJoin`;
  the lower cause and original/working join witness remain in failures.
  Body-reset cells become a block-scoped `let` at the initializer inside the
  loop body. Cell-state SSA proves initialization exactly once per generation,
  including loops that would revisit the store without renewal. Header-copy
  projection deliberately retains typed `kSourceScope` and is follow-up work.
- The existing resource-exhaustion exclusion accounts for allocation after
  departure; raw observable-resource analysis refuses. Exception/local/capture
  input, phased import, working environments, cells, family writes, evaluation,
  operands/origins, tree flow and recovery independently replay the evidence.
  Newly admitted cleanup/finally catches reuse the existing guarded catch-payload
  proof; no new finally rule, source premise or ignored throwing anchor is added.
- The real O0 fixture has **330 Node comparisons**: multiple cells, old closure
  writes, initialization callbacks and shared/primitive values, nested scopes,
  zero iterations, continue/break/throw/finally, await and rejection. Header-copy
  is an exact typed negative. Owned body/certificate mutations cover slots,
  saved values, interference, phi edges, parents, generations, Commits, coverage
  and limits, plus copy/block/renumbering invariance. Fresh-entry fixture output
  remains **926 bytes, byte-identical** to the baseline engine.
- Required make targets passed; source-regression passed **65/65**. All **16**
  related ISA Python tests passed. New ISA/unit/scale tests are separately
  registered, following existing ISA label practice. Complete IDF avoids
  repeated per-cell liveness walks; 100/200/201/400/800-cell charged work is
  **313868 / 634917 / 645280 / 1418395 / 3112657**, within the N log N bound.
- All **40** inputs, no language flag, match read-only `csr90/def` for every
  previously complete record: **617 → 618 / 1007**, zero regressions, zero text
  changes over **3,596,767** prior complete-source bytes, and zero changed typed
  failures elsewhere. Only **o14/16446 TaskpoolAsyncLevel** becomes complete.
  Measured CLI peak RSS across these runs is **50,364,416 bytes**. Service
  m60551 (original 313 / working 310) and DataDriver m42717 (633) retain their
  nested iterator-close `kMultipleExits` blockers; that work is deferred.
- Full authoritative Debug CTest swept **967** tests in **3105.52 s**.
  Its initial 35 failures contain the same 34 B-state failures plus the stale
  concurrent-metadata expectation below. After that exact rerun, the final
  result is **933 pass / 34 persistent**, zero newly failing and zero newly
  passing existing tests. All three new tests pass. Exact names and comparison:
  `build/env-renewal/ctest-comparison.{json,md}` and adjacent full/rerun logs.
  The ISA ledger passed over **1159** ABC evidence inputs with unchanged
  **222 SupportedVerified / 21 SupportedUnverified / 61 Unmeasured /
  28 NonExecutable**; evidence is in `build/env-renewal/isa/`.
  A Node 25 Acorn stack overflow in the loop-transition harness was corrected
  with the neighboring test's explicit 4096-KiB stack allowance; all **108**
  emitted sources were verified identical to the baseline and assertions stay
  intact. The concurrent metadata test now requires Taskpool completion and
  runs all five records through its existing default/alias recompilation and
  module/kind/sendable/request oracles; its exact rerun passes.
- Change inventory: **27 production files, +1949/-53 lines**;
  **16 test/fixture files, +654/-3 text lines**, including four new ABC binaries;
  CMake **+11/-2**. Complete paths and per-file counts:
  `build/env-renewal/changes.json`. Unrelated `sample.tar.gz` is untouched.
- Evidence: `build/env-renewal/{cohort-final/comparison.json,related-results.json,
  scaling-final.log,fresh-comparison.json}` and
  [environment-renewal.md](environment-renewal.md). Samples, input ABCs and
  `build/review` were not modified. cc review rerun: 65/65, cohort csr91/def vs csr90/def 617→618 (o14 TaskpoolAsyncLevel), zero regressions/text changes.

## Sole source engine, increment B (2026-10-27)

- Retired the eight non-Source identities and `WithLanguageConstructors`.
  One explicit typed registry owns SourceV1–V10 writing, parsing and identity
  validation; published numeric IDs 8–17 and labels are unchanged. Retired
  labels/IDs refuse with `RouteReceiptError::kIdentity`, with negative tests.
- Removed constant constructor/capture/forwarding/lazy-import/array-spread and
  callable-text selectors. Every semantic owner, capture/store, effect,
  exception, operand, origin, flow and recovery proof remains in place.
  `RealmBindingOrigin` retains explicit-host provenance and the existing wire
  labels/key. `ResourceFailureScope::kObservable` and pinned arithmetic,
  call-result, pending-exception and private-value analysis inputs remain live.
- Source tests now select retained identities; raw numeric refusals use the
  analysis API. Historical SourceV5 still tests the pre-native-arguments frame
  snapshot ABI. Partial-expression tests retain their pinned refusal/partial checks below
  the source target; the now-complete V10 projections also have Node coercion
  oracles. Class gaps use genuine private-value operands instead of retired
  numeric-policy refusals. Source-regression membership stays at 65.
- Full authoritative make passed: `cmake --build build/regression -j 8`.
  `ctest --test-dir build/regression -L '^source-regression$' -j 2
  --output-on-failure` passed **65/65**. Historical ID/label, retired-receipt,
  raw numeric/capture/ABI, native naming and coercion oracles passed. All **218**
  existing Verify/Prove symbol names remain; production removes **633** lines
  and adds **160** (net **473 fewer**). No semantic proof/verifier was removed.
- All 40 exploration inputs, no language flag, match read-only `csr89/def`:
  **1007 records / 617 complete**, identical status/typed causes and **3,596,767**
  complete-source bytes, zero differences. Evidence and binary fingerprint:
  `build/contract-b/cohort-final/comparison.json`. No review tooling, review
  output, samples or input ABCs were changed; no new source premise.
- `python3 tests/isa/coverage_matrix.py` passed with unchanged totals:
  **222 SupportedVerified / 21 SupportedUnverified / 61 Unmeasured /
  28 NonExecutable**. Binary fingerprint and full log:
  `build/contract-b/coverage.log` (same binary as the cohort comparison).
- Full CTest swept **964** tests, including all serial graph tests. The final
  exhaustive rerun of its initial failures leaves **930 pass / 34 persistent
  A-state failures**, exactly the same names: **zero newly failing, zero newly
  passing**. Initial B fixture failures were corrected by moving retired-policy
  negatives to raw analysis, retaining meaningful identity/capture counterexamples,
  and adding native coercion/NaN/reentrant-TDZ oracles; all were rerun. Exact
  names, status comparison, commands and JUnit evidence:
  `build/contract-b/ctest-comparison.md` and adjacent JSON/XML/log files.
  `tree_structure_test` remains in the pre-existing set; its retired opt-out
  assertion was migrated without concealing that status. The 34 old failures
  and the same 390 incomplete/refused cohort records remain outside this cleanup.
- Reviewed by cc (gates rerun: 65/65, cohort `csr90/def` vs `csr89/def` 617→617
  with zero text changes, ledger unchanged). Changed-file inventory:
  `build/contract-b/changed-files.txt`. Raw arithmetic/call-result/pending-exception
  and private-value proofs retain their original analysis meanings; published
  retired contracts are rejected rather than upgraded.

## Sole CLI source target, increment A (2026-10-27)

- User decision 2026-10-26: retain `--language-source` as the sole target.
  `kSourceContract` now selects existing `kLanguageSourceV10`; no language flag
  and `--language-source` are aliases. Manifests/receipts retain the exact
  `language_source_v10` label. This adds no premise. Source-output selectors
  and raw analysis semantics remain separate.
- Both source CLIs reject arithmetic/numeric/constructor selectors before input
  access or output staging. `ExportError::kArguments` is appended (13), with the
  existing `usage:` prefix. Shared typed removed-option diagnostics also guard
  corpus inspection, scan and capability arguments. Inspection/publication and
  inherited-default call sites were audited; there is one shared default.
- Migrated CLI harnesses to V10, removed obsolete contract-off rows, and retained
  semantic oracles, exact remaining refusals and explicit pinned analysis/ABI
  fixtures. Contract mutations now use an actually different retained identity.
  The consolidated CLI test checks alias identity, permutations/duplicates,
  conflicting views, removed routes, exact errors and filesystem non-effects.
  Source-regression membership stays at 65.
- Full rebuild exposed a stale synthetic phased-construction fixture: it passed
  a normal-parent class without the required phase binding. The fixture now
  encodes its real handler and creator occurrence, then uses shared creator
  preparation/binding and the parent capture tree. All production verifiers are
  unchanged; the existing construction Node oracles pass.
- ISA recovery/evidence uses one canonical `language_source_v10` key and checks
  manifest identity independently of argv. Retired evidence is rejected, never
  relabelled. Deprecated recovery snapshots were measured anew without changing
  ABCs. The default ledger cache is keyed by production binary fingerprint;
  explicit output directories retain strict cache identity checks.
- Acceptance: `cmake --build build/regression --target source_regression
  abc_structure abc_semantic isa_coverage_probe -j 8` passed; the full make tree
  was also built. `ctest --test-dir build/regression -L '^source-regression$'
  -j 2 --output-on-failure` passed **65/65**. CLI/importer/probe and corrected
  construction checks passed. Full CTest before/after swept **964** tests;
  final status after migration reruns is **930 pass / 34 persistent pre-existing
  failures**, with no newly failing test. The faithful isolated baseline has
  **929 pass / 35 failures**, including a community ability worker termination;
  that test passes under V10. Registration replacement is arithmetic CLI →
  consolidated source CLI. Full names, status changes and runner corrections:
  `build/contract-a/ctest-comparison.md`; machine-readable comparison alongside.
- All 40 exploration inputs were emitted in both invocation forms and compared
  to read-only `build/review/csr88/ns`: **1007 records / 617 complete**, zero
  status/cause differences, zero complete-source byte changes, and identical
  default/alias manifests. Direct-run evidence:
  `build/contract-a/cohort-final/comparison.json`. No cohort tool or review
  output was modified; dated corpus evaluations were preserved without append.
- `python3 tests/isa/coverage_matrix.py` passed: **222 SupportedVerified /
  21 SupportedUnverified / 61 Unmeasured / 28 NonExecutable**, unchanged.
  Current binary-bound evidence is under `build/isa-language-source-v10/`;
  command logs and the complete changed-file list are in `build/contract-a/`.
- Increment B remains pending: retired engine variants/policy branches and the
  dense label registry are deliberately retained in A. Preserve typed historical
  Source V1–V10 identities, explicit realm-binding provenance and live runtime
  proof inputs when performing B. Iterator-close and renewal work remains parked.
  No commit or push was performed for this increment.

## Guarded catch payloads with current-activation evidence (2026-10-26)

- Legacy-first third input route: ordinary input validation and the old guarded
  retry stay unchanged. The new throw-domain owner validates current SSA
  definitions/uses, copied identities, every phi predecessor and all incoming
  Catch sources. A sparse occurrence DAG proves non-Hole facts through guarded
  edges, phi inputs and catch/rethrow transport, including loops. Only certified
  throw-to-Catch dependencies are filtered; unrelated payload uses keep Hole.
  No source premise or default iterator/concurrent policy changed.
- Immutable shared evidence survives import and recovery. Exception-input,
  imported-phase, evaluation, operand, tree-flow and recovery verifiers recheck
  it independently. Guard/phi/activation/coverage failures retain typed
  `analysis::ExceptionThrowDomainError` causes. PMR buffers and actual shared
  control blocks are prepaid; the proof arena receives its byte grant after
  its control block is charged. Sparse indexed work targets O(M log M).
- Real O0 `guarded_catch_payload` fixture: **216 Node comparisons**, plus a
  combined array-pattern/for-of/await/outer-catch typed control negative. Unit
  coverage includes guarded phi arms, catch/copy/rethrow, current loop values,
  direct-edge/split-block phi equivalence, an unguarded Hole throw, changed phi
  predecessor, wrong guard direction, replaced loop payload, missing coverage,
  exact/minus-one budgets and
  200/201/400/800 widths. Typed causes are checked at the family failure boundary.
- Acceptance: authoritative make-tree build (`source_regression abc_structure
  isa_coverage_probe -j 8`) succeeds; `ctest -L '^source-regression$' -j 2`:
  **65/65**; the new Python test plus `phased_defaults`, `normalized_protocols`,
  `array_patterns` and `phased_member_calls`: **5/5 OK**. Focused throw-domain,
  failure-routing and phased import/flow checks: **5/5**. The final build and
  all checks were repeated after the allocation-order and edge-query corrections;
  all pass.
- Direct `abc_structure` byte comparison of all **40** inputs under both flag
  sets against read-only `csr87`: **617/617 ns**, **549/549 no**, **0 regressions,
  0 text changes**, **1,166** previously complete source files byte-identical.
  No cohort tools were run. Outputs and evidence are under
  `/private/tmp/abcd-guarded-compare-euc08j9g` (report:
  `/private/tmp/guarded-compare-report.json`).
- Whole-record o32/58223 service remains **partial (status4)**. m60551 no longer
  refuses `ExceptionInputError::kInternalValue` at original2193/working1497.
  Its next omitted-member cause is `PhasedMethodError::kControl` (6) →
  `ExceptionControlError::kMultipleExits` (4), **region8, body original313 /
  working310, handler338 / working335**. Original exits **336→340** and
  **327→363** (working333→337 and324→360). Iterator-close ownership/control
  remains outside this increment; Taskpool renewal and DataDriver nesting are
  still subsequent work, and the default-flags iterator-policy issue is parked.
- Details: [exception-throw-domain.md](exception-throw-domain.md). No commit/push.

## Phased literal defaults and typed protocol-rebase causes (2026-10-26)

- `PhasedFileFailure` retains `ProtocolRebaseError` semantic causes (`kInput`,
  `kAnchor`, `kCollision`, `kDispatch`) through the route/manifest/CLI chain.
  File-level resource/work mappings follow the existing quota convention.
  A refused relocation is checked through CLI JSON in `async_failure_test`.
- `PhasedParameterDefaults` owns the original phase graph/body and the ordered
  strict-undefined decisions, provided/missing edges, initialized SSA identities,
  initializer operations and original capture Before/Commit/storage evidence.
  Only a legacy length refusal enters projection; existing rest routes stay
  separate. The residual is reimported before capture planning, and
  `ProjectDefaults` rechecks it. The normal-parent default path and the ABI
  `.length` equality are unchanged. No new source-language premise.
- Primitive and string literal defaults move to native parameter syntax only
  with original phase-SSA use closure (including catch snapshots), private-cell
  identity and nonthrowing/order proofs. ABI, operands/origins, exception flow,
  RecoveryFlow parameter ports and family writes recheck the certificate.
  Generator entry additionally proves a closed, acyclic private prologue and
  callee identity. No arbitrary catch/finally or effectful initializer admission.
  Proof/index work targets O((N+E+U+P) log(N+P)); new arenas, sparse maps, shared
  owners and comparison/copy work are prepaid. Design: [family-defaults.md](family-defaults.md).
- Authoritative build passes:
  `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`.
  `ctest --test-dir build/regression -L '^source-regression$' -j 2 --output-on-failure`:
  **65/65 pass**, 100.58 s. `phased_defaults_test.py`, `normalized_protocols_test.py`
  and `array_patterns_test.py` are **OK**. The new fixture has **357 positive
  Node comparisons**, plus typed effectful-default and unchanged phased-rest
  negatives. Mutation/budget/CLI tests pass **6/6**; the selected generator-entry
  regressions pass **14/14**. The 200/201/400/800 proof work counts are
  694240 / 697646 / 1847792 / 3896438 for 1625 / 1633 / 4339 / 9139 instructions.
- Direct `abc_structure` comparison of all 40 inputs per flag set against
  read-only `csr86`: **616/616 ns** and **549/549 no** previously complete files
  remain byte-identical, **zero regressions/text changes**. No cohort tool ran.
  Whole record **o32/15324 is complete with --language-source** (status 0):
  m16026 emits `static async hypiumInitWorkers(abilityDelegator, scriptURL, workerNum = 8, params)`.
  With `--language-numeric --language-constructors`, the next refusal is
  **m16135 handleWorkerTestResult, pc 405**, `PhasedMethodError::kControl` (6) /
  `ExceptionControlError::kMultipleExits` (4): region 0 body 405/handler 430,
  exits 428 -> 432 and 419 -> 441. That control gap remains outside this increment.
- Evidence and exact commands: [build/phased-defaults/acceptance.md](../../../build/phased-defaults/acceptance.md).
  Input ABCs, `samples/` and `build/review/` were not modified; no commit/push.

## Normalization composition: await/yield coordinates after array-pattern folding (2026-10-26)

- Soundness fix, applied **unconditionally**, with no legacy-first gate:
  `protocol_rebase.{h,cc}` composes surviving `AwaitSite.pc`/`mode_pc` and
  `YieldSite.pc`/optional `mode_pc` through the fold's original-provenance map.
  These are working **byte offsets**, not instruction indices. Original resume,
  rejection, continuation and yield RETURN-route evidence stays original.
  Surviving original anchors cannot be absorbed by a fold. The old
  `array_patterns.awaited` fixture folded only after its sole await, so neither
  await anchor moved; it did not exercise this ordering.
- Array folding publishes its input fold ranges. The producer and independent
  verifier check injective coverage, opcode/operand/branch identity, anchor
  provenance, collisions, intact retained protocol intervals and selected catch
  correspondence. Removed anchors never map into replacement instructions.
  Invalid composition now retains typed `ProtocolRebaseError` causes (see the
  follow-up above); resource/work limits retain their file-stage convention. No opcode or source premise was added.
  The new shared mapping/dispatch pass targets O((I+T+H+A+Y) log(I+T+H)) with
  prepaid mapping, claims, certificate vectors and dispatch scratch.
- All streams enter the shared composition before phased import: ordinary and
  concurrent async, synchronous and asynchronous generators. The fixture has
  **187 Node differential cases** (55 async, 132 generator) for patterns before,
  between and after suspension, multiple folds, catch/rejection, iterator
  effects/errors, NEXT/THROW/RETURN and object/error identity. Unit mutations
  cover removed/split anchors, corrupted input/output modes, anchor collision,
  original RETURN routes and changed handlers, plus exact/exhausted byte/work
  budgets and 200/201/400/800 sizes.
- Existing owner limitations remain typed negative fixtures: async-generator
  array-pattern examples fail `FunctionEmitError::kKind` before folding;
  concurrent async remaps its awaits, then fails `ConcurrentError::kCorrespondence`
  in its pre-fold one-to-one publication check. These are not stale-certificate
  admissions or claims of new source support. Design: [array-patterns.md](array-patterns.md).
- Authoritative build passes:
  `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`.
  `ctest --test-dir build/regression -L '^source-regression$' -j 2 --output-on-failure`:
  **65/65 pass**, 101.60 s. Both `python3 tests/isa/array_patterns_test.py` and
  `python3 tests/isa/normalized_protocols_test.py` are **OK**. The new unit passes.
- Related command:
  `ctest --test-dir build/regression -R '(async|generator|await|protocol_rebase|array_pattern|normalized_protocols)' -j 2 --output-on-failure`:
  **39/42 pass**, 18.99 s. Three pre-existing failures reproduce with committed
  HEAD versions of both changed existing translation units, linked before the
  unchanged archive (no stash/worktree/source replacement):
  `file_generator_return_source_test` and `file_generator_return_loop_source_test`
  hit draft `TreePrintError::kResourceLimit` at loop_closure_file_test.cc:1311;
  `async_semantics_test` aborts with `std::bad_variant_access`. The untouched older
  build reproduces them too. No expectations or budgets were weakened.
- Direct `abc_structure` comparisons against read-only `csr85` outputs across
  all 40 inputs per flag set: **616/616 language-source** and **549/549
  language-numeric + language-constructors** previously complete records remain
  byte-identical; **zero text changes**. An initial plain-default invocation did
  not match the `no` baseline's numeric/constructor contract; that comparison
  was stopped and rerun with its actual flags. No cohort tool was run.
- Whole-record **o32/58223 service is partial** (`source_status: 4`), not complete.
  The stale-await refusal at m60551 original1015/working711 is gone. The next
  omitted member is m60551 (`asyncRunSpecs`), original **2193**, working **1497**,
  `ExceptionInputError::kInternalValue` (1), exception node1226/value48, at
  `ADD2_IMM8_V8` (v19). This separate value-domain proof gap remains refused.
- Evidence: `build/normalized-protocols/` contains build/test logs, the direct
  byte comparison and service receipt, baseline source/object replay and its
  failure logs. No input ABC, paired source, `samples/` or `build/review/` changed;
  no commit/push. The pre-existing untracked `sample.tar.gz` remains untouched.

## Shared uniform exception staging — increment 1 (2026-10-26)

- Added `ExceptionCopyEmission` with `StageGroup`/`StageCoverage`: original
  exceptional bundles remain authoritative; each physical prefix assignment
  owns its syntax once, with complete per-edge/operation/copy coverage. Uniform
  snapshots require retained operands available after their establishing Commit,
  the same handler/slots, and a legal entry before the whole emitted expression.
  Selection discovery carries pending obligations; evaluation, composition,
  forest/tree emission, operands, flow, origins and recovery recheck them.
- Recovery consumes the existing checked module-read/guard and initialized-cell
  GetValue correspondences. Full-completion dominance plus bidirectional
  universal boundary histories prove one stage per expression evaluation,
  including loops; a shared write index rejects slot interference. Shared slots
  remain physical through copy/storage cleanup because catch-entry bypass and
  inline comma staging are deferred. The final fallback revisits conservative
  raw guard-use counts only with the common sole canonical-use proof.
- Both existing schedules retain first refusal. The uniform trial runs only
  for an unmet native Reference with nonempty staging, admitting the retained
  refusal and trial arenas together and reserving downstream work. Known proof
  work is charged; failed subpasses without full cost reports consume their
  reserved allowance. New indexes target O((N+E+U+K) log(N+K)), linear storage,
  prepaid allocation and typed refusals. No source-language premise was added.
- Promoted `staged.js`: **52** Node cases for failure timing, getters/coercions,
  nullish arms, call failures and array/object/function/primitive results. Kept
  the original **114** cases, plus a typed unproved capture/guard refusal.
  Certificate/physical-tree/recovery mutations cover source, slot, placement,
  coverage, entry and handler; boundary tests reject one-time staging for a
  repeated expression. Exact/exhausted budgets and 200/201/400/800 scales pass.
- Whole-record **CameraService is complete**: `source_status: 0`,
  `source_complete: true`, no `source_failure`; entity 13268 pc 138 is admitted.
  **OhReport** is byte-identical to o32 (12,483 bytes, SHA-256
  `cfd968198580026d80c5ae584fecd040cea5d7d4f2a94e6b4eacf5e216f3cb47`);
  **EditPage** is byte-identical to o36 (9,294 bytes, SHA-256
  `46f67c1226d6e78a9cb665230a3edd5d1bd2ca68c886c366ea64e6398437869a`).
- `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`:
  passes. `ctest --test-dir build/regression -L source-regression -j 2 --output-on-failure`:
  **65/65** pass (100.53 s). `python3 tests/isa/phased_member_calls_test.py`:
  **OK**, **166** differential cases plus typed refusal. Related sweep:
  **14/14** pass (17.86 s); `exception_copies_test`: **1/1** pass.
  Commands, file list and logs: `build/phased-member-calls/shared-staging/acceptance.md`.
  Design: [call-references.md §5.6](call-references.md#56-uniform-exception-snapshots-for-composed-phased-expressions-2026-10-26).
- Remaining limits: nonuniform/unavailable snapshots and unproved guard or
  suspension compositions keep typed refusals; no general catch/finally work.
  No commit/push, cohort tools, paired-source engine input, or modifications to
  input ABCs, `samples/` or `build/review/`.

## Phased prefix scheduling stability — review fix (2026-10-26)

- Took option B: run the complete original phased pipeline with predicate-only
  prefix discovery first. Preserve that schedule when all member References
  close; retry once with selection enclosures only for an unmet Reference.
  The census shares CallPlan binding classification, excluding protocol calls
  and undefined-receiver apply calls from member obligations. Typed `PhasePrefixDomain` selects the independently recomputed equations in
  builder, refresh, binding and fresh verification. The retry charges original
  work plus the Reference census and releases original arenas before rebuilding.
  No names, paths, printed text, layout tests or new source premise participate.
  Existing complexity and typed resource/refusal obligations remain binding.
- The regression unit uses a retained getter shared by a predicate and arm in
  an already-complete value call. It now keeps its original prefix/snapshots;
  legacy member-call compositions keep their domain too. Forged domain changes
  refuse; exact/exhausted budgets and 200/201/400/800 scaling cover preserved
  schedules and the expanded repair. The 114-case Node differential still passes.
- Fresh o32 whole-record emission restores **OhReport.mjs byte-for-byte** against
  the read-only `build/review/csr82/ns/o32` baseline: **12,483 bytes**, SHA-256
  `cfd968198580026d80c5ae584fecd040cea5d7d4f2a94e6b4eacf5e216f3cb47`. `cmp` exits 0.
  Output: `/private/tmp/abcd-phased-ownership-review-2mz3in37/final-o32`.
  The review diff/baseline were read only; no cohort tools ran.
- `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe phase_composition_test -j 8`:
  passes. `ctest --test-dir build/regression -L source-regression -j 2 --output-on-failure`:
  **65/65** pass. `python3 tests/isa/phased_member_calls_test.py`: **OK**.
  Additional related ISA/composition sweep: **14/14** pass.
  Fresh CameraService failure is structurally identical: entity **13268**,
  pc **138**, CallPlanError **4** / CallReferenceError **1** / TemporaryReason **4**;
  the nonempty catch-staging limit is unchanged. Commands and evidence:
  `build/phased-member-calls/review-stability/`. No commit/push; input ABCs,
  `samples/` and `build/review/` were not modified.

## Phased member-call argument composition (2026-10-26)

- Extended the shared phased predicate-prefix index with original selection
  enclosures: condition/arm roots and exact merged-value/phi-edge occurrences.
  A retained getter used by the predicate and a selected arm can now belong to
  one argument-local prefix. Existing effect order, canonical-use scope,
  composition, receiver/call, exception and final-tree/recovery proofs still
  decide admission. Builder, refresh, original-site binding and fresh selection
  verification reconstruct the index. Storage is prepaid; added indexing is
  linear before existing sorts, within O((N+E+U+K) log(N+K)). No source premise
  was added. Design and staging limit:
  [call-references.md §5.5](call-references.md#55-complete-phased-argument-subtrees-2026-10-26).
- Added pinned O0 `phased_member_calls` ABCs, append-only ISA producer, and a
  **114-case** Node differential: the original concatenation reproducer,
  templates, before/after await, both nullish arms, optional calls inside member
  arguments, independent conditional subtrees, getter/argument/coercion/call
  failures, callee replacement, receiver identity and an independently throwing
  callee-base getter. A separate live-result fixture preserves the typed catch-staging refusal. Composition units cover
  equivalent register copies, escaped inputs, unrelated effects, omitted-prefix
  and per-throw-handler mutations, exact/exhausted budgets and retained-input
  wrapper scaling at 200/201/400/800.
- Authoritative build passes:
  `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`.
  `ctest --test-dir build/regression -L source-regression -j 2 --output-on-failure`:
  **65/65** pass. `python3 tests/isa/phased_member_calls_test.py`: **OK** (114 Node
  cases plus the typed refusal). The prior 11 ISA source tests plus
  `isa_wide_calls_source_test` and the new producer pass: **13/13**; fresh
  `phase_composition_test` also passes (**14/14** combined sweep).
  Commands, logs and current record status: `build/phased-member-calls/`.
- **CameraService remains incomplete**, method entity **13268**, pc **138**:
  `CallPlanError::kReference` (4), `CallReferenceError::kNotInline` (1),
  `TemporaryReason::kCrossRegionValue` (4). Fresh whole-record emission to
  `/private/tmp/abcd-phased-member-final-92e73ds6/record` confirms this; EditPage
  remains complete. The method has a separate nonempty catch-copy obligation:
  bytecode register v4 holds the current result and remains live after catch.
  Every logger-span throw stages that value into the same private catch slot
  (current graph: source 33, catch phi 19, slot 0). At the length getter pc 119,
  selection discovery refuses the staged arm before composition can run.
  Equal snapshots are insufficient placement evidence: catch staging remains
  statements at original Before ports, and inline emission still rejects
  `kCatchStaging`. An additional exception-copy placement/coverage certificate
  and emitter/operand/flow/recovery work are required; this increment preserves
  the refusal rather than discarding those obligations. No cohort tools ran;
  input ABCs, `samples/` and `build/review/` were not modified. No commit/push.

## Classes in phased creators, increment 1 (2026-10-26)

- Added a borrowed normal/phased `ClassCreator`, one phased class inventory and
  original-PC index, and a Before/environment/Commit/exception occurrence proof.
  Classes use the existing creator preparation/descendant/binding pipeline and
  exception-aware capture planner. Phased function bindings remain separate.
  Forest/operand/finish/family-write checks require the real binding and fresh
  occurrence; scope independence alone no longer admits a phased class. Fresh
  exception-tree verification preserves execution point, Commit availability and
  the creation exception edge. No source-language premise was added. Design:
  [phased-classes.md](phased-classes.md).
- Added the pinned O0 `phased_classes` fixture, append-only ISA producer and
  **28-case** Node differential: both reproducers, captured parameters/mutable
  cells/catch locals, escaping methods, async fulfillment/rejection before and
  after await, generators, fresh identity and initialized module function reads.
  Site/PC/environment/Before/Commit/original-coordinate and missing-binding
  mutations refuse with typed errors, including independent family-write checks.
  Inventory work at 200/201/400/800 sites: **5215/5241/16315/33115**, over
  **6025/6055/20876/42476** actual value inputs (compiler register copies differ).
  Exact-work and exhausted-work/byte checks pass; these are inventory measurements.
- Authoritative build passes:
  `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`.
  `ctest --test-dir build/regression -L source-regression --output-on-failure`:
  **65/65** pass. `python3 tests/isa/phased_classes_test.py`: **OK** (28 cases).
  Related ISA source sweep: **11/11** pass. Class/capture checks including the
  new proof test: **6/6** pass. The existing deferred-loop regression now reaches
  typed `kClassDeferredDeclaration` (16), preserving its refusal and location
  assertions. Normal `local_classes` and `inherited_modules` source bytes match
  the pre-change CLI baseline exactly. Commands/logs: `build/phased-classes/`.
- Descendant heritage retains `kClassHeritage` (17); no member installation or
  initializer is fused across exception ports. Computed/static forms outside the
  shared path and deferred/unsupported capture obligations remain typed refusals.
  Node is independent source evidence; no Ark/device, full-process RSS or cohort
  run was performed. No input ABC, `samples/` or `build/review/` was modified.
  Changes remain uncommitted at the user's request.

- Review correction (2026-10-26): removed discarded `({});` from the new phased
  class output. The allocation was an unused private Hole token for absent
  heritage; NEWLEXENV already had the checked environment disposition. The
  shared Hole protocol now records non-native phi storage, freshly rechecked
  by evaluation verification. Heritage-only pure transport uses anchors with
  no token; real comparisons/rethrows/phi transport keep their source token.
  Added the ISA text assertion and typed proof mutation; no premise was added.
  Rebuilt the authoritative targets and reran source-regression **65/65**, the
  **28-case** Python/Node fixture, the **11/11** ISA source sweep, **2/2** proof
  units and **3/3** exception/completion Node tests. Normal local_classes and
  inherited_modules source bytes still match the saved baseline. Logs and
  read-only CameraService diagnosis/proposal: `build/phased-classes/review-fix/`.
  CameraService method 13268 (`getSupportedCamerasFn`) still refuses at pc 138:
  saved `Logger.info` from pc 44 remains a cross-region root across the optional
  access and concatenations in its message argument; the member-reference call
  proof requires inline ownership. A small O0 JS reproducer fails identically;
  controls without that combined phased expression succeed. No implementation
  of this follow-up, cohort tool run, commit or push was performed. The user's
  cohort review reports EditPage complete in both flag sets with zero prior
  complete-record text changes or regressions; that evidence was not rerun here.

- Review evidence: cohorts 614 -> 615 / 547 -> 548 (o36 `EditPage.mjs`
  complete in both flag sets), zero regressions and zero text changes
  (`build/review/csr82`); source-regression 65/65 at preset parallelism.
  o36 `CameraService` now stops later, at a phased call whose member callee
  read crosses an optional-chain template argument (CallReferenceError).

## Range derived constructor control, increment 1 (2026-10-26)

- Added a shared range certificate for every super/return/check/binding site,
  receiver-state CFG dataflow and SSA identity/return proofs. Branch-local super,
  early object/function/primitive returns, undefined completion, repeated super,
  loops and pre-super this reads use native constructor semantics. Throwing
  checks retain physical flow phases and all-site verification. No source
  premise was added. Spread/forwarding/implicit admission paths are unchanged;
  only existing transparent-rethrow normalization admits handlers.
- Added `tests/fixtures/isa/derived_control/` with pinned O0 compiler command and
  source/ABC/tool hashes, a Python ISA producer and 57-case Node differential.
  Registered its CTest beside array_patterns and appended its coverage producer.
  Existing derived analysis tests also cover shared guards, mode mutations,
  missing receiver checks and zero work/byte budgets. Accounted general-proof
  work at 200/201/400/800 sites: **110416/112169/232061/486455**; the doubling
  assertions pass. Existing decoded initialization cases: **720**.
- Authoritative build passes:
  `cmake --build build/regression --target source_regression abc_structure isa_coverage_probe -j 8`.
  Required `ctest --test-dir build/regression -L source-regression --output-on-failure`
  passes **65/65**. `python3 tests/isa/derived_control_test.py` passes (57 Node
  outcomes); the derived/derived_control/super_stores/construct_spread/
  inherited_modules/local_classes/instance_fields/wide_ops ISA source sweep
  passes **8/8**. Final targeted `derived_constructor_test` passes.
- Additional derived/forwarding/capture/heritage/class-initializer sweep:
  **10/15** pass. The five derived_cells/literal_receiver failures reproduce
  **5/5** on a fresh source snapshot/build of starting HEAD `f14c96d8`, with the
  same family diagnostic/tree cause and assertion at line 412. They remain open
  pre-existing failures, not passing evidence. Full commands/results and logs
  are retained under `build/derived-control/`.
- Existing `derived/basic-O0.abc` generated source is byte-identical to its
  pre-change output, including implicit/spread subclasses. Forwarding `fields`
  and `pure` outputs are byte-identical to a fresh starting-HEAD CLI build;
  forwarding unit/CLI checks pass. This is local fixture evidence only. No cohort
  tools, full-corpus RSS run or Ark/device execution was part of the
  implementation round. Review evidence: cohorts 613 -> 614 (o38 `driver.mjs`
  complete; its derived constructor prints correct native `super`/`return null`
  with residual `this;` reads and an unfolded `null !== (void 0)` selection, a
  readability follow-up), 547 unchanged, zero regressions and zero text
  changes (`build/review/csr80`). General catch/finally, spread
  control-flow expansion and unproved receiver/return forms remain out of scope.

## Array patterns, increment 1b: native source (2026-10-26)

- `ValueArrayPattern` lowers like any ordered user-code operation: shape
  `kInput` (step/close read the private record through the new
  `InputEvaluation::kPatternRecord`, protocol purpose, `PatternRecord` domain
  only), tree node `ArrayPatternExpr`, callback effects, operand verification in
  `tree_operands` under `ArrayPatternAcquisition` (V10 premise of 2026-10-23).
  The verified tree keeps `r = Acquire(e); [t =] Step(r)...; Close(r)` as
  ordinary statements with temporaries.
- `PlanArrayPatternSurfaces` (printer-only, in `PrepareSourceVariables`) certifies
  each run that is contiguous in one block, untouched by omission, motion,
  replacement, loop-header or snapshot projections, with all step/close
  operands reading the acquire's record. It prints `[t, , u] = e;` or, when
  every bound target is a `let`/`const` initializer with distinct storage, one
  `const`/`let` pattern declaration; folded steps/close keep boundary origins.
  An uncertified `ArrayPatternExpr` refuses to print.
- Evidence: fixture `tests/fixtures/isa/array_patterns` (holes, trailing hole,
  reassignment, dead inner pattern, try, loop, await) with a 39-case Node
  differential of the logged iterator protocol (cached next, per-element steps,
  return only when not done, none after a throwing step, throwing return,
  non-iterables); all seven destructurings of o38's `onRemoteMessageRequest`
  decompile (that record stays blocked by its derived constructor: conditional
  `super` plus `return null`). Cohorts unchanged (613 / 547, no text changes,
  `build/review/csr79`); ISA ledger unchanged (`isa-cc22`). The dev-tree sweep
  shows 34 failing tests that fail identically at 28dc7123 (pre-existing; next
  task); no new failures.
- Still refused (unfolded by the normalizer): empty patterns, captured
  (`STLEXVAR`) targets in the source layer, patterns nested in a for-of region,
  defaults, rest and nesting.

## Array patterns, increment 1a: analysis layer (2026-10-25)

- `NormalizeArrayPatterns` (source layer, run in the phased file reader after
  generator/async normalization) matches the exact pinned O0 es2panda
  array-pattern protocol for holes and single register/STLEXVAR targets, checks
  closure (no outside branch/handler into the interior) and that removed
  protocol registers are dead at every exit, removes the protocol and its try
  regions, rebases offsets and emits `PatternSite` certificates. The lifter turns
  them into `ArrayPatternOperation` (acquire/step/close) with a dedicated
  `ValueKinds::PatternRecord` internal record, imported as `ValueArrayPattern`.
  Design: [array-patterns.md](array-patterns.md).
- Not yet source: evaluation/tree/verification of the pattern statement is the
  next increment; such methods now refuse at evaluation planning
  (EvaluationShapeError) instead of the earlier region/control refusals.
- Evidence: cohorts unchanged (613 / 547), no text changes (`build/review/csr78`);
  misc-evidence array-pattern refusal cause and the register value-flow kind
  enumeration updated.

## Sendable local and lazy module reads (2026-10-25)

- `LDSENDABLELOCALMODULEVAR` (narrow/wide) lifts as a local, and
  `LDLAZYSENDABLEMODULEVAR` (narrow/wide) as a lazy external, module read in
  the sendable domain (v7 `LdSendableLocalModuleVar` /
  `LdLazySendableExternalModuleVar` resolve the executing sendable function's
  module record). FunctionInput now requires owner/load domain agreement for
  local loads too (the sendable-local proof), so the module enclosure accepts
  local bindings in sendable trees. Lazy and external sendable reads still need
  their hole-guard pair; a sendable local read may carry the ordinary
  initialized-local proof instead.
- Evidence: recovery fixtures module-sendable-lazy / module-sendable-local
  (260 imports/locals: narrow and wide), O0 and default lazy complete with the
  isa_recovery Node differential; default local refuses typed
  (EvaluationError / LiteralError on the 260-element literal). Ledger (`build/review/isa-cc20`): SupportedVerified 218 → **222**, Unmeasured 65 → 61. Cohorts unchanged (613 / 547), no text changes (`build/review/csr77`).

## Intrinsic TypeError throws; generator-normalized ledger rows (2026-10-24)

- THROW_CONSTASSIGNMENT and THROW_NOTEXISTS lift as
  `ThrowKind::kIntrinsicTypeError` (v7 `RuntimeThrowConstAssignment` /
  `ThrowThrowNotExists` create a fresh realm TypeError, no user code; the
  const-assignment name register only feeds the unpreserved message). They
  print like the pattern-coercibility throw, `throw ({} = null)`, a native
  intrinsic TypeError without a global lookup.
- ISA probe (test-only): in a generator/async-generator method that the
  production `NormalizeGenerator` accepts, an instruction refused by raw
  lifting and removed by that normalization is reported with producer
  `abcd::source::GeneratorNormalization` (rows also carry `roles`).
- Evidence: fixture const_assignment (Node 4); throw evidence const fixtures now take a Node differential. Ledger (`build/review/isa-cc19`): SupportedVerified 211 → **218** (generator/async-generator creation, state and settlement, THROW_NOTEXISTS, THROW_CONSTASSIGNMENT), Unmeasured 72 → 65. Cohorts unchanged (613 / 547),
  no text changes (`build/review/csr76`).

## Native instance fields; gap regions (2026-10-24)

- Stored instance initializers (`instance_initializer` + private slot +
  constructor-entry `callruntime.callinit`) become native class fields for
  base classes; design in [instance-fields.md](../instance-fields.md). Derived
  classes, capturing initializers and private names stay refused.
- Exception regions: a try region lying wholly between an open region's
  protected body and its handler (array-destructuring normal close) nests in
  the next enclosing region instead of failing `kCrossingScopes`.
- Evidence: fixture instance_fields (Node 8; dropped-field mutant fails).
  Cohorts 612→613 / 547 (o32 ArgumentMatchers), no regressions, no text
  changes (`build/review/csr74`).

## Object-literal methods (2026-10-24)

- `CREATEOBJECTWITHBUFFER` method entries (`key + METHOD* + METHOD_AFFILIATE`)
  are indexed creation occurrences with a key ordinal, bound at the object
  instruction (normal and phased parents), read as family children and
  printed as native shorthand `[async ][*]key(params) { … }` (v7
  `CreateJSFunctionInLiteral`: no-prototype non-constructor; `CloneObjectLiteral`
  sets env and home object). Bindings are keyed by (operation, ordinal); family
  writes require one child edge per method entry. Accessor placeholders and
  async generator methods stay refused. Design: [object-buffer-source.md](../object-buffer-source.md).
- Evidence: fixture object_methods (Node 9 cases: captures through try,
  receivers, key order, name/length, non-constructability, async/generator).
  Cohorts 611→612 / 546→547 (o12 query_auth complete), no regressions, no
  text changes (`build/review/csr71`).

## Deferred declarations with several stores (2026-10-24)

- A deferred cell's declaring store in another block than its allocation was
  admitted only as the cell's single store. It is now also admitted when it
  dominates every other access of the cell (`let timer = null; function
  done() { … timer … } … timer = later;`), one dominance query per access.
- Evidence: fixture deferred_stores (Node 4; baseline refuses). Cohorts
  unchanged (611/546); o32/58223 moves from refusal to partial (status 4):
  only member m60551 asyncRunSpecs (an array-destructuring for-of nested in
  a for-of) is omitted. Sweep: only known failures.

## Captured for-of/for-in loop variables (2026-10-24)

- es2abc stores the iteration value into a fresh per-iteration environment
  when a closure captures the loop variable. The lexical-store verifier now
  accepts a stored value whose use is a verified protocol input (for-of
  iteration input / for-in enumeration input, indexed once by use) whose
  expression is the store's right-hand side. Output: `for ($k of xs) { let
  $local = $k; … }`, a fresh binding per iteration.
- for-in head scope: a non-throwing environment pop does not separate the
  acquisition from `next` in the order proof; forwarded handler blocks admit
  typed `scope_pop` operations in for-in recovery.
- Evidence: o32/46008 hypium configService completes (611/620 source;
  previous unchanged 546/620); no other text changes. Fixture
  captured_loop_bindings (Node: deferred closures per iteration); baseline
  refuses it. for_in_plan_test's `captured` case moves from refusal to a
  proved plan (its context-free evaluation/emission checks skip cell graphs).
  o32/58223 returns to its root m58418 (deferred cell for child m59227).
  Remaining: a captured `let` loop variable reassigned in the body
  (variable projection) and for (let i…) per-iteration copies.

## for-in keys as method-call receivers (2026-10-24)

- A for-in key value (`kNextResult`, incl. copies) is the loop variable for its
  iteration: the call plan's stable-receiver check and the tree operand
  receiver check accept it, as they already do for for-of bindings
  (`for (k in o) k.run(c)`).
- Evidence: for_in_rhs gains receiver cases (Node 12). Cohorts unchanged
  (610/546), no text changes; o32/58223 advances to m61403, a for-in whose
  loop variable is captured per iteration (same family as for-of 46008).
  property_receiver_test (abcd_analysis unit) aborts identically at the
  session-start commit 76f52498; recorded as pre-existing.

## for-in with a protected right-hand side (2026-10-23)

- es2abc protects the for-in RHS (property read/call) and the acquisition by
  one transparent rethrow region. The emission view now admits other throwing
  operations in that forwarded region; recovery maps each to a forwarded
  exception whose target is the forward's destination catch (or the caller),
  and requires the operation's own source action to throw exactly there with
  no finalizer.
- Evidence: o32/21089 hypium core completes under both flag sets (610/620
  source, 546/620 previous); no other text changes. Fixture for_in_rhs (Node
  12: RHS getter/call throws, break, order); baseline refuses it.
  for_in_evaluation_cli moves 21089 to the completion list; async_failure
  follows 58223 to m58646's later call plan. A for-in whose advance is itself
  inside a user try still refuses. Sweep: only known failures.

## Async `arguments` prelude; refined shared-terminal follows (2026-10-23)

- Async prelude: GETUNMAPPEDARGS before ASYNCFUNCTIONENTER is admitted like a
  hoisted function creation (effects only kArgumentsRead|kAllocation; Ark
  snapshots before the promise, the spec inside FunctionDeclarationInstantiation
  after it; only allocation failure differs, excluded by the contract).
- Control planning: a refined shared terminal is skipped as an early abrupt
  arm only when the sibling arm does not itself fall into it (postdominance);
  otherwise it is the join (`if (a) { if (b || c) return; } if (d) {…}`). The
  refined pass only runs after a first-pass conflict.
- Evidence: fixtures async_arguments (Node 4) and control_shapes
  guardThenBranch (Node 224 total). Cohorts unchanged (609/545); o32/58223 now
  reaches m58646's for-in catch state (shared with o32/21089). Sweep: only
  known failures.

## for-of bodies with nested user try statements (2026-10-23)

- Close-entry loop discovery follows exception arcs into live Catch nodes; a
  Catch is a forest root only when nothing raises into it (a user catch that
  rejoins the loop no longer makes it irreducible).
- Protocol forwarding leaves a non-forwarding try that lies wholly inside a
  protocol loop body as an ordinary user try (merged wrapper intervals,
  O((W+R) log W)); both the seal and the control projection pass the
  loop-body wrapper regions.
- The for-of iteration proof's loop forest gives ordinary try wrappers
  fan-out arcs to their body and handler (back edges mapped to topology arc
  ids); counts and activation states propagate from a wrapper into those
  entries instead of seeding them as fresh roots.
- Evidence: fixture for_of_user_try (catch with effects, continue, rethrow,
  replacement throw, async awaits): Node 60 cases incl. iterator return.
  Cohorts unchanged (609/545); o32/58223 now reaches m59447 (async completion
  check). Still refused: break from a catch and try/finally in a for-of body.

## Statement units never enter a condition prefix (2026-10-23)

- `ControlVertex::statement` marks try wrappers, try exits and protocol close
  units. Regional decision discovery refuses a prefix whose follow chain from
  the evaluated node to its predicate contains such a unit (e.g. the finally
  pending-throw check of `if (c) { try {…} finally {…} }` sharing the `if`'s
  join); planning then stays ordinary. Layout is otherwise unchanged.
- Evidence: o24/37520 Camera_js CameraService (releaseCamera) completes under
  both flag sets (609/620 source, 545/620 previous); no other text changes.
  control_shapes gains finally-in-if cases (Node 192). evaluation_input_cli
  expectation moves to completion. Sweep 504: only known failures.

## Split loop-exit corridors; local-class capture requirements (2026-10-23)

- Loop exit corridors: es2abc's shared `jmp` to a for-update block is split
  per incoming edge. When a loop's retained continuation is itself a private
  one-arc corridor into the node the absorbed exits now reach, absorb it too
  so all exits converge (only loops that would otherwise refuse with
  `ControlError::kLoopExits` are affected).
- Descendant classes: the blanket `kClassCaptureRequirements` gate is lifted
  once `BindCreatorClasses` has bound every member against the creator's
  actual storage and no body needs a deferred declaration. Unsatisfiable
  demands (e.g. a grandparent binding the intermediate function never
  captures) still fail binding as kClassCaptureRequirements; late `let`
  declarations still refuse as kClassDeferredDeclaration.
- Evidence: o1/3011 CardCalc completes under both flag sets (608/620 source,
  544/620 previous); no other text changes. Fixtures loop_corridors (Node 329
  cases) and local_classes (live captures, shared mutation, module binding);
  creator_classes_cli_test now publishes `member` with a Node differential.
  Sweep 500: only known failures.

## Control planning: exitless try wrappers and empty decision arms (2026-10-23)

- `ControlTermination::kExitless`: a try wrapper with no exit port (body and
  handler only return/throw/diverge) cannot fall through to an enclosing arm's
  continuation. Planning treats it like kNormal (no layout change); the region
  verifier no longer refuses it inside a bounded arm (`if (a && b) return;
  try {…}`).
- The planner falls back from a short-circuit decision to an ordinary
  conditional when the continuation join equals the shared target (an empty
  shared arm, e.g. `else if (c) { if (d) return; }`), and, in projection views
  only, when the join is the private terminal fallback while the shared arm,
  which is the lexical follow, is not all-abrupt (a try's normal exit port).
- Evidence: o15/37098 KikaInput KeyboardController completes (607/620 source;
  previous unchanged 543/620); o36/11209's m12194 completes and the record
  now stops at a class creation in a phased method (kPhasedSite, shared with
  o36/19453). No other text changes. Fixture control_shapes: Node 128 cases
  (baseline refuses). Sweep 484: only known failures.

## Phased creators hand on initialized module slots (2026-10-23)

- Children of a phased creator inherit the creator's own creation-time
  initialized module slots (no parent-local stores), so unguarded local module
  reads in their closures are proved. See module-reads.md "Phased creators
  hand on their entry set".
- Evidence: o8/10284 KeyboardController completes under both flag sets
  (cohorts 605→606/620 source, 542→543/620 previous; zero regressions, no
  other text changes). Fixture inherited_modules Node differential 7 traces;
  class_omissions_cli / evaluation_failure_cli expectations move from partial
  to complete. Sweep 458: only known failures.

## for-of body scope cleanup and sequential loops (2026-10-23)

- for-of bodies with a captured block binding (a `poplexenv; throw` cleanup
  try forwarding into the close handler) and sequential for-of loops in one
  method now complete. Body proof admits trys wholly inside the wrapper body;
  forwarding admits scope pops and ends in protocol-owned handlers whose entry
  coverage is certified; recovery resolves such forwards to the throw-close
  entry and keeps typed exclusions (resource, number identity, guards). The
  blanket multi-acquisition gate is now true nesting via derived loop bodies.
  Details: for-of-remaining-close.md "Body scope cleanup and sequential loops".
- Evidence: fixture tests/fixtures/isa/for_of_scopes (O0) Node differential
  274 cases (`isa_for_of_scopes_source_test`); for-of tests 47/47;
  source-regression 65/65; broad sweep 261 tests with only known failures
  plus async_failure_cli_test, whose o32/58223 expectation moves forward
  (m61706 completes under --language-source; next stop m61057 PC192).
  Cohorts unchanged (605/620, 542/620), zero text changes.
- Remaining gates on the o32 cluster: 15324 FunctionAbiError 7 (m16026);
  42397 true nesting; 46008 captured loop binding (declaration-form for-of);
  58223 m61057 async for-of exits; break out of a scoped body
  (kEnvironment); user try in a for-of body.

## Readable slice 4: loop headers (2026-10-23)

- Loop header pieces were each wrapped in their own `(` `)` / `(…, true)`
  because they may compose inside conditional arms. A piece that fills a whole
  for/while slot (a full Expression context) now prints without that outer
  grouping (LoopHeader/LoopHeaderCursor `top`). The last item of a comma list
  prints at assignment level; nested compositions (the `&& (` exits and
  conditional arms) keep their parentheses. The prefix initializer statement
  `( … );` no longer double-wraps its items (LoopInitializerCursor `grouped`).
  The for-init slot keeps item grouping (Expression[~In]).
- Effect: `(($phi = 0));` → `($phi = 0);`, `for (…; ($i < n); …, (++$i))` →
  `for (…; $i < n; …, ++$i)`. 66 / 43 complete files change (source /
  previous flags). grouping_bytecode.py --changed-only: 66/66 and 43/43
  bytecode-identical at default and O0, with Node 66/66 and 43/43. Completion
  unchanged (605/620, 542/620). source-regression 65/65; the broad sweep
  failures are only the known list.

## Readable yield spelling (2026-10-23)

- YieldExpr printed its own parentheses, `(yield x)`, in every context. It now
  prints `yield x` / `yield* x` with an assignment-value operand. Its
  assignment-level precedence (TreeExpressionPrecedence) lets the enclosing
  operand context add grouping where the grammar needs it (operand of a binary
  operator, conditional test, and so on). Generator fixtures still pass (42 +
  21 Node cases). file_async_generator_yield counts `\byield` instead of
  `(yield`. No complete cohort record changes (605/620, 542/620).

## Async generators: entry resume slot liveness (2026-10-23)

- NormalizeGenerator refused any user touch of the async generator's entry
  resume result/mode registers. It now refuses only when they are observed:
  InitialSlotsObserved runs a forward two-bit may-hold-entry-value analysis
  over normal successors (a suspend resumes at the next instruction) and user
  catch handlers. Masks grow monotonically, so each instruction is processed
  at most three times; the mask and worklist are charged before allocation.
  A read before an overwrite still refuses.
- Simple async generators now complete at O0 (`yield await x`, sequential
  yields): `tests/fixtures/isa/async_generators` with
  `tests/integration/async_generators.mjs` (21 cases: next/throw/return plans,
  sent values, for-await). Yields in loops still refuse at
  AwaitCatchError::kObservedRegister: the async return-at-yield route reuses a
  resume mode register as its resolve value, which is the documented
  unsupported injected-return case. The ledger is unchanged (210 verified),
  because CREATEASYNCGENERATOROBJ and the async generator settle instructions
  have no per-instruction lifter. Cohorts unchanged.

## Synchronous generators complete (O0); coroutine ledger rows (2026-10-23)

- generator_completion: this SDK opens the generator's completion catch at
  PC 0, before the frame copies, not at CREATEGENERATOROBJ. NormalizeGenerator
  now accepts a catch start anywhere in the non-throwing prefix (fresh
  environment, frame copies and fresh-cell copies, with allocation failure
  excluded). Simple generators, generators with sent values in loops, and
  `yield*` delegation now complete at O0. Default-optimized generator lowering
  (hoisted constants, register mode compare, sta/lda rethrow) and try/finally
  generators still refuse.
- New `tests/fixtures/isa/generators` (O0) with `tests/integration/generators.mjs`
  (42 cases: next/throw/return plans, sent values, yield* to traced iterators
  with and without return/throw, arrays). throw-evidence `delegate-o0` now
  completes and passes a 9-case differential for THROW_NOTEXISTS. The
  isa_coverage_matrix_test fixture moves to the generator ABC, which still has
  a raw refusal (CREATEGENERATOROBJ).
- Probe (test-only): coroutine protocol instructions refused as
  kUnsupportedInstruction under a supported profile report their typed
  LiftCoroutineInstruction result; profile refusals are never overridden.
  Pinned specimen expectations are refreshed for exactly those rows: 4 current
  and 16 deprecated (supported profiles only).
- Ledger (`build/review/isa-cc20`): SupportedVerified 206 → **210**
  (RESUMEGENERATOR, GETRESUMEMODE, SUSPENDGENERATOR, ASYNCFUNCTIONAWAITUNCAUGHT),
  Unmeasured 77 → 73. Cohorts unchanged (605/620, 542/620).

## Async preludes, deferred cells, cleanup handler moves (2026-10-23)

- Async prelude (async_completion.cc): a hoisted function declaration
  (DEFINEFUNC, CreationKind::kFunction, home kCurrentFunction) before
  ASYNCFUNCTIONENTER is admitted when allocation failures are excluded (same
  contract as the NEWLEXENV prelude). Its effects must be within heap, module
  and environment reads plus allocation. The spec runs
  FunctionDeclarationInstantiation after NewPromiseCapability; creation runs no
  user code and no call is admitted before the promise, so only OOM timing can
  differ.
- Completion catch: an optimizer reload `sta c; lda c;` before
  ASYNCFUNCTIONREJECT is accepted (acc unchanged), and a code_size-0
  completion catch (es2abc) is accepted as extending to the end of code.
- Deferred initialization (exception_locals.cc): a captured cell with several
  direct stores now has a deferred initialization when one store dominates all
  the others (that store is the declaration; the rest are assignments). The
  existing conditions are unchanged: Language closure writes (no reset to
  Hole) and allocation dominance.
- Environment cleanup (environment_cleanup.cc): a handler may contain
  `sta vR`/`lda vR` moves around POPLEXENV (each `lda` reads a register saved
  in the same handler; the THROW leaves the method). A code_size-0 handler
  extends linearly to its first THROW. The moves are reported as a new
  CleanupInstructionKind::kMove ("move" in positions and instruction sources).
- Effects: o32/58223 (hypium service.mjs) passes the async prelude and the
  `done`/`timer` capture, and now stops at a different method's
  ExceptionControlError::kMultipleExits. The class-field sample passes cleanup
  and stops at the stored instance initializer (CreationContextError::kKind).
  Default-optimized async fixtures expose further gaps (promise identity,
  zero-length user handlers, await regions); these were not pursued, because
  cohort builds do not use that shape. Cohorts unchanged (605/620, 542/620).

## CALLRUNTIME_CALLINIT lifted as CALLTHIS0 (2026-10-23)

- interpreter-inl.cpp:1499 implements CALLINIT as "same as callthis0":
  accumulator callee, explicit this register, no arguments, result in acc.
  named_invocation lifts it on the same ReceiverCall path; there is no new
  semantics. Records with class field initializers still refuse in the
  initializer projection and environment cleanup (the instance initializer
  stored in a lexical slot and called by CALLINIT; the default build's
  `sta; poplexenv; lda; throw` cleanup handler with code_size 0). That
  projection is the next class-field step. Cohorts unchanged. The
  current-variant lift expectation is refreshed, and isa_coverage_test's
  unsupported sample is now CREATEGENERATOROBJ.

## Transparent sta/lda rethrow handlers; derived fixture (2026-10-23)

- `EraseTransparentRethrowRegions` admits a handler sequence of
  `sta vR`/`lda vR` moves followed by THROW, where each `lda` reads a register
  stored from acc in the same sequence. acc still holds the caught exception
  and the registers are dead because THROW leaves the method; the original
  "no region covers a handler" condition is unchanged. Multi-instruction
  sequences are admitted only in the trailing chain of handler sequences that
  end the method, which the cleanup removes whole. Mid-method sequences (such
  as the for-in acquisition handler) keep their regions as before, because the
  protocol recognizers depend on them. Without that restriction three o32
  records regressed; with it, both cohorts are unchanged (605/620 source,
  542/620 previous; zero regressions and zero text changes). This is the
  optimizer's form of PandaGen::AddCatchBlockForImplicitSuperCallChecks.
- Effects: default-optimized implicit derived constructors and explicit
  `super(...)` constructors complete. Recovery fixtures super-computed and
  super-named, and throw-evidence super and delete_super default builds,
  complete and pass their checks. The delete_super check keeps asserting
  that the SDK's delete-this lowering differs from the source. The wide-call
  arrow-super refusal is now DerivedProjectionError::kProtocol at both
  optimization levels. A zero-length catch handler extent (es2abc code_size 0)
  was explored and is not needed for these cases; it is not committed.
- New test-only `tests/fixtures/isa/derived` (Base, implicit and explicit
  derived constructors, `extends Array`, empty bases; default/O0) with
  `tests/integration/derived.mjs` (63 cases: `new` and Reflect.construct with a
  subclass new.target, prototypes, lengths, names, calls without new).
- Ledger (`build/review/isa-cc16`): SupportedVerified 203 → **206**,
  SupportedUnverified 24 → 21.

## Copy-separated module read guards (2026-10-23)

- Default-optimized es2abc can emit `ldlocalmodulevar k; sta vN;
  throw.undefinedifholewithname "x"`, where `sta` moves before the guard.
  Module-read facts now find the HoleGuard after accumulator-to-register copies
  in the same block (`ModuleReadFact::guard`). `CopyOnlyModuleGuardInterval`
  admits only pure, non-throwing ValueCopy ops between the read and its guard,
  with contiguous orders. module_guards, module_evaluation (ownership/order)
  and the evaluation verifier's ordered walk accept that interval. Phased owners
  keep exact adjacency. The copies observe nothing and cannot throw, so the
  guard still checks the read's value at the read's position; this is linear
  in the gap.
- Effects: the default-optimized SDK recovery fixtures module-external,
  module-lazy, module-local and module-sendable now complete and pass their
  Node differentials. super-computed and super-named default builds, and the
  implicit derived constructor (`class D extends B {}`), now stop at the
  zero-length catchall handler (CatchRegionError::kHandlerShape), a separate
  gap. Expectation updates: public_tdz default now matches the O0 refusal, and
  guarded_captures `branch` refuses at FunctionTree instead of EvaluationShape.
  module_evaluation_test's guard-identity mutation still yields kOwnership.
- Cohorts unchanged (605/620 source, 542/620 previous flags; zero regressions
  and zero text changes).

## ISA coverage15 — wide-encoding occurrence oracle (2026-10-23)

- Test-only. `tests/fixtures/isa/wide_ops`: TYPEOF_IMM16 (more than 256 IC
  slots, default/O0), JNEZ_IMM32 (a 2000-statement `if`, default) and
  JEQZ_IMM32 (a 2000-statement `else`, default), with a Proxy-traced Node
  differential (`tests/integration/wide_ops.mjs`, including throwing reads).
- JMP_IMM32 is emitted only by the O0 if/else build, which exceeds the existing
  per-function memory budget. Function memory grows linearly (about 31 KB per
  statement: 25/38/69 MB RSS at 500/1000/2000 statements), so this is a budget
  limit, not super-linear growth. It stays unverified.
- Ledger (`build/review/isa-cc15`): SupportedVerified 200 → **203**,
  SupportedUnverified 27 → 24.

## ISA coverage14 — operator/call occurrence oracle (2026-10-23)

- Test-only. New `tests/fixtures/isa/operators` (default/O0 SDK ABCs, both
  complete under V10) and `tests/integration/operators.mjs`: 524 Node cases per
  ABC over `% <= > >= << >> >>> & |`, unary `+ ! - ~ typeof`, truthiness,
  `in`/`instanceof` (including Symbol.hasInstance and non-callable RHS),
  NaN/Infinity, spread calls, 6-argument range and this-range calls, named
  object-literal functions and `debugger`, with traced valueOf/toString order,
  BigInt mixing and Symbol coercion errors. Registered as an oracle producer.
- Ledger (`build/review/isa-cc14`): SupportedVerified 182 → **200**,
  SupportedUnverified 45 → 27; Unmeasured 77 unchanged. Notes: es2abc drops
  `debugger` in these builds (DEBUGGER stays unverified), and conditions use
  `callruntime.istrue`, not plain ISTRUE. Class field initializers
  (CALLINIT) and `super(...xs)` at default optimization (PhasedMethodError 5)
  still refuse and were left out of the fixture.

## ISA coverage13 — namespace imports (GETMODULENAMESPACE) (2026-10-23)

- Implemented by Claude after the switch to Claude-independent development.
  GETMODULENAMESPACE imm8 and WIDE (es2abc uses WIDE from index 0x80) lift as
  an external module read whose slot is the module-request index
  (`request_namespace`). Source resolution maps that request to its unique
  namespace import entry and the canonical external binding slot
  (`ModuleReadBinding::binding_slot`; the original read is retained for
  correspondence). New `ModuleReadProof::kNamespace` covers the unguarded,
  never-Hole read; the value rule is Language. V10 `ModuleNamespaces()` is
  required. Phased owners refuse.
- Output: `import * as ns from "m";` plus the entry's captured lexical copy
  `let $localN = ns;` at its original initialization point. A readability
  alias (using `ns` directly) is a later printer step.
- Fixtures: `tests/fixtures/isa/module_namespace` (basic and wide, default and
  O0, SDK es2abc). Node traces cover value reads, a method call, live binding
  updates, keys, identity, toStringTag, default, strict write failure and
  extensibility; they match the original in a separate process per side.
  Scale: 200/201/400/800 namespace imports. A single function capturing 800
  lexical bindings hits the pre-existing printer storage limit (also on plain
  captured lets at baseline), so the scale source splits the reads across
  functions of 100.
- The misc_evidence namespace fixtures now complete (expectations updated),
  and the current-variant lift expectations for both opcodes are refreshed.
- Ledger (`build/review/isa-cc13`): SupportedVerified 175 → **182**,
  SupportedUnverified 50 → 45, Unmeasured 79 → 77; no backward moves. Cohorts
  vs 36b395f9 unchanged: 605/620 and 542/620, zero regressions and zero text
  changes. source-regression 65/65; sweep failures are only the known list.

## ISA coverage12 — V10 contract; computed function names; dynamic import (2026-10-23)

- `LanguageSourceV10` = V9 plus four separately versioned user-approved
  predicates (2026-10-23): array-destructuring acquisition, dynamic import,
  computed function names, and module namespace. V1–V9 keep their meanings.
  Accepted differences and citations are in [language-source.md](language-source.md);
  the design note is [isa-v10-recovery.md](isa-v10-recovery.md).
- Consumed so far: STOWNBYVALUEWITHNAMESET (both widths) → `{[k]: function(){}}`
  with LiteralPlan key/value ownership and independent verification, and
  DYNAMICIMPORT → `import(x)` with typed semantics and original-event
  correspondence. Module namespace and array-pattern recovery are not yet
  implemented (the predicates exist; refusals stay closed).
- `isa_coverage_test` used DYNAMICIMPORT as its "unsupported" sample; it now
  uses CALLRUNTIME_CALLINIT, which is still unsupported.
- Ledger (rerun into `build/review/isa-cc12`): SupportedVerified 171 → **175**,
  SupportedUnverified 51 → 50, Unmeasured 82 → 79, NonExecutable 28; no
  backward moves. Both cohorts vs 602a4a1e: **605/620** source and **542/620**
  previous flags, with zero regressions and zero completed-text changes.
  source-regression 65/65. The touched sweep failures are the known
  family_source_cli, tree_structure, try_tree, class_tree_source and
  try_tree_source.

## ISA coverage11 — global hoisting; private constructor spreads (2026-10-22)

- Consumed the user-approved V9 extension for entry STGLOBALVAR through [[Set]]
  and a pre-existing global accessor. Removed only the temporary accessor
  publication gate; original declaration/order/owner/input/exception checks
  remain. All eight previously gated SDK var/function ABCs complete. All 18
  script fixtures now complete under V9; previous flags retain metadata-only
  refusal. The predicate/version is unchanged. The enum value is retained for
  old diagnostic compatibility; no synthetic const throw was added.
- NEWOBJAPPLY both widths now consume the existing independently verified
  private dense array/cursor proof as a native constructor argument carrier.
  Only direct fresh function/class identities qualify; unknown host constructors
  still refuse with kConstructorIdentity. Indexed extraction cannot observe the
  private own data properties, so this does not widen the V5 APPLY premise.
  Inner spreads use V1. Evaluation, CallPlan, TreeFlow and recovery recheck their
  existing original event/consumer/catch correspondence. Array elisions refuse;
  syntax checking uses the ownership DFS and existing role storage, avoiding
  per-parent subtree scans. No index allocation occurs without an actual array
  initialization proof. Previously successful output is unchanged.
- Four complete SDK constructor ABCs cover both widths, mixed spreads and wide
  cursor stores; two negative ABCs retain exact constructor-identity causes.
  Node traces include custom iterator acquisition/next/value, sparse/string
  sources, throws in each iterator stage and a throwing constructor, plus
  constructor name/length and result arguments. C++ mutations recheck missing /
  forged constructor/array bindings, owners, cursor equations and elisions;
  copies/block splits and 200/201/400/800 exact byte/work admission are tested.
  At 800 spread+element steps: **2,755,918 bytes / 1,743,850 CallPlan work**;
  split/copy **5,167,024 bytes / 3,572,184 work**. No budget was raised.
- The misc list is **not all recovered**. Twelve new SDK default/O0 emitter
  probes are independently disassembled, decoded and refusal-tested.
  TOPROPERTYKEY is emitted for computed class fields/methods. LDSYMBOL has a
  dynamic PandaGen case but no found caller; ordinary Symbol source uses a
  global lookup. CLOSEITERATOR is not emitted by the observed dynamic SDK array
  pattern, which expands close explicitly. Its arbitrary acquisition difference
  is outside V2's for-of-only approval. Namespace imports need request/type and
  lexical initialization correspondence (native/CJS returns raw exports);
  arbitrary dynamic import defers ToString to a job; numeric name-setting fast
  paths differ from native string names. These stay refused and supply no
  successful oracle. Computed class-key and complete array-pattern certificates
  remain unimplemented; no NonExecutable claim is made for them.
- Ledger **164/53/87/28 → 171/51/82/28**
  (Verified/Unverified/Unmeasured/NonExecutable), **1,092 ABCs / 1,574,098
  instructions**, zero probe failures and no backward verified-profile moves.
  Seven profile-6 promotions: LDGLOBALVAR, STGLOBALVAR, NEWOBJAPPLY both widths,
  STOWNBYVALUE both widths, CREATEARRAYWITHBUFFER_IMM16. The two new/extended
  oracle producers attest **108 executed Node cases in 20 artifacts**; Ark
  runtime stays null. The 2,184 sequential production recovery RSS reports peak
  at **119,963,648 bytes**, below the 1,000,000,000-byte process limit.
- Original ABC / emitted source round trips at matching default/O0 modes:
  **7 exact / 15 differ / 0 unverified** after the existing lexer export-alias
  adaptation. Initial unadapted constructor compilation had four string-export
  parser failures, retained separately. Differences remain reported: prior
  script completion/inert O0 loads and pool offsets; existing inferred-function-
  name private wrappers; inert fresh-class prototype reads/IC renumbering;
  independent function installation ordinal names/registers. No normalization
  or grouping-token equivalence claim for full source recovery. Every emitted
  positive fixture passes Node syntax and its intended differential assertions.
- Final full build passes; source-regression **65/65**, all scale **21/21**,
  ISA **28/28**, touched sweep **258/264**. The six failures are documented
  pre-existing family_source_cli, tree_structure, try_tree, literal_construct,
  class_tree_source and try_tree_source; literal_construct also reproduces at
  wtbase (`tests/integration/literal_construct.cc:143`). No existing source
  spelling assertion was weakened; only historical refusal-to-completion
  expectations changed, with differentials.
- OLD **85452c0a**: fresh 40-input comparisons remain **605/620** source and
  **542/620** previous flags, with zero regressions, new cohort completions,
  completed text changes or contract-label changes. Fixture completions are
  separate from these unchanged cohort totals.
- Docs/evidence: [isa-misc-constructors.md](isa-misc-constructors.md),
  [language-source.md](language-source.md), `build/review/isa-r11/`,
  `build/review/isa-r11-work/`. Generated Markdown is refreshed; JSON remains
  under build. No commit, push or stash; `sample.tar.gz` is untouched.

## ISA coverage10 — V9 script entry; var/function host boundary retained (2026-10-22)

- Added independent `GlobalScripts()` in **LanguageSourceV9**; CLI, route
  receipts/round-trip tests and ISA oracle expectations select V9. Historical
  contracts retain their meanings. The required
  `grep -rn language_source_v8 tests tools src` is empty; the historical V8
  serialization name remains in the public contract definition.
- New `script_tree` route and `ScriptScopeProof` own actual same-file script
  entry, declarations and global accesses independently of module enclosure.
  Raw global writes now lift through the production effect/operand adapters;
  ValueGlobalWrite preserves original input/name, effects and exception exit.
  The verifier freshly checks original graph facts and TreeSemantics. Printer
  preflight requires the seal and actual method ownership. Private root locals,
  unsupported activation/phase and unowned var accesses retain typed refusals.
- **Partial, not full global-script completion:** eight lexical/class/closure/
  error SDK ABCs and two sloppy-write ABCs complete; eight var/function ABCs
  remain at **ScriptScopeError::kHostGlobalAccessor (10)**. Pinned STGLOBALVAR
  invokes an existing global setter during entry instantiation; native var /
  function declaration instantiation does not. The two approved differences
  do not expressly include it. The additional decision was requested; publication
  stays closed for those declarations until supplied. No refusal counts as
  support. Existing historical script probes retain exact current refusal
  boundaries. Standard-side hostile-accessor behavior is tested without claiming
  Ark VM execution.
- All 18 new ABCs retain metadata-only status with previous flags. Eight
  positive V9 oracle artifacts attest **16 executed Node cases**. Script/module
  compilation mode and differential runner dependencies are now hashed and
  independently checked; the event signature distinguishes global operation
  kinds. The two approved script differences are explicit exclusions, and the
  sloppy difference fixture emits no successful Node oracle.
- Strict original-ABC/es2abc comparisons at matching default/O0 modes: **4 exact /
  6 differ / 0 unverified** across the ten completed fixtures. Every difference
  is retained and explained: inert O0 self-register copies/value-call zero loads,
  explicit undefined script completion/directive loads, and physical pool
  offsets. No register/branch/handler normalization or false equality pass.
  All ten emitted fixture files pass `node --check` and their intended Node
  differential assertions. SDK 200/201/400/800 script stress fixtures complete;
  C++ mutations cover owner/entry/name/value/kind, missing commits and exception
  correspondence. Exact derivation admission at 800: **63,209 bytes / 24,603
  work**, with one-less limits refused.
- Ledger **159/54/91/28 → 164/53/87/28**
  (Verified/Unverified/Unmeasured/NonExecutable), **1,074 ABCs / 1,572,511
  instructions**, zero probe failures and no backward variant/verified-profile
  move. The 2,148 sequential production recovery reports peak at
  **119,947,264 bytes RSS** (below the 1,000,000,000-byte process limit). New Verified profile-6 rows: TRYSTGLOBALBYNAME both widths,
  STTOGLOBALRECORD, STCONSTTOGLOBALRECORD and STOBJBYNAME_IMM16. LDGLOBALVAR /
  STGLOBALVAR stay unverified at the pending var-declaration boundary.
- OLD **22b9a31a**: fresh 40-input comparisons are **605/620 → 605/620** source
  and **542/620 → 542/620** previous flags, with **zero regressions, new
  completions or completed text changes**. Only V9 manifest labels change.
  There are zero executable script entries in the exploration cohort (387
  no-module records are metadata without func_main_0). Across the measured
  fixture manifests, 34 records select script entry: 12 complete / 22 refused.
- Full build passes; source-regression **65/65**, all scale **19/19**, ISA
  **25/25**, touched sweep **192/197**. Its five failures are the documented
  pre-existing family_source_cli, tree_structure, try_tree, class_tree_source,
  try_tree_source. Final focused legacy/source/route/oracle tests pass; no
  existing printed-spelling assertion was weakened or changed (only version
  labels and historical script status assertions). New oracle mutation suite
  passes **13/13** Python cases. Source expectations were searched for affected
  contract labels; no previous completed source spelling changed.
- Evidence: `build/review/isa-r10/`, `build/review/isa-r10-work/`,
  [isa-global-scripts.md](isa-global-scripts.md),
  [language-source.md](language-source.md). Generated matrix JSON stays under
  build; the Markdown report is refreshed. No commit, push or stash;
  user-owned `sample.tar.gz` untouched.

## ISA coverage9 — private prototype literals; globals/throws remain partial (2026-10-22)

- Both SETOBJECTWITHPROTO widths now retain a typed literal-mutation effect,
  prototype input, target/result identity, Commit and exception exit. Existing
  LiteralPlan ownership/order/catch proofs are reused; TreeFlow checks the
  original kind and RecoveryFlow reconstructs a distinct prototype action.
  Tree structure rejects duplicate native prototype setters. The printer emits
  `__proto__: value` only from this effect; ordinary data keys keep their prior
  computed spelling. No contract or successful-plan admission was loosened.
- Four complete SDK records at default/O0 verify both widths and field order,
  primitive/null/object/function prototypes, nested/fresh identity and throws.
  Four negative records keep exact nonprivate-target / computed-DefineField
  refusals. SDK scaling covers 200/201/400/800 allocations; component tests also
  check exact work/byte boundaries, copies, block splits, missing/reordered
  commits and forged property effects. At 800 fields the literal plan retains
  **3,600 bytes**, with **114,674 work / 296,802-byte admission** normally, or
  **461,234 work / 1,403,736-byte admission** with split copy corridors.
- Ledger **156/55/93/28 → 159/54/91/28**
  (Verified/Unverified/Unmeasured/NonExecutable), **1,056 ABCs** and
  **1,565,773 instructions**, no probe failure and no backward verified-profile
  move. New Verified rows are both SETOBJECTWITHPROTO widths and
  CREATEOBJECTWITHBUFFER_IMM16, all in SDK profile **6**. The two new oracle
  producers attest **76 Node cases**; Ark runtime remains unmeasured.
- Partial scope is explicit: script globals are **not recovered**. Ten real
  non-module probes show that native global lexical activation/TDZ and sloppy
  unresolved writes are not established by the current contract. Their current
  route emits metadata only, not completed source. The throw family is also
  **not complete**: const binding/throw correspondence, register-named guards,
  yield* throw-resume and invalid-super protocols remain refused. SDK delete
  super lowers to delete-this; the test observes this discrepancy and does not
  create a successful oracle. See the cited evidence note below.
- Strict `grouping_bytecode.py` on four prototype records plus the valid O0
  super-check fixture: **2 exact / 3 differ / 0 unverified** separately at
  default and O0; all **5** emitted files pass Node syntax. All callable bodies
  in the two prototype differences are exact; only independent function
  installation order and physical literal/string placement change. The super
  fixture uses the existing private heritage inlining and object-result super
  return projection; its additional undefined comparison is inert. Differences
  remain reported, never normalized into passes. The grouping-only token
  checker correctly rejects these full source-recovery comparisons (5/5);
  no token-equivalence pass is claimed.
- OLD **dac3bfb5**: both fresh 40-input comparisons remain **605/620** source /
  **542/620** previous flags, with **zero** regressions, new completions or text
  changes in previously complete records. No contract-label change.
- Full build passes; final fixed source suite **65/65**, all scale **17/17**,
  ISA **23/23**, and touched sweep **191/203**. Its 12 failures are the listed
  pre-existing family_source_cli, tree_structure, try_tree, class_tree_source,
  unguarded derived_cells/literal_closure/derived_literal_receiver,
  captured/forwarded/reversed-initialization receiver variants, and
  try_tree_source failures. The affected-spelling grep also selected **40**
  tests through their actual fixture commands: **37 pass**, with only known
  tree_structure, phased_literal and phased_arm_selection_source failures.
  No existing printed-spelling assertion changed.
- Evidence: `build/review/isa-r9/`, `build/review/isa-r9-work/`; design and exact
  remaining boundaries:
  [isa-globals-prototype-throws.md](isa-globals-prototype-throws.md).
  No commit, push or stash. User-owned `sample.tar.gz` remains untouched.

## ISA coverage8 — wide ranges and strict super stores (2026-10-22)

- `LanguageSourceV8` inherits V7 and adds only the user-approved
  `WideRangeCalls()` predicate. WIDE_CALLRANGE uses the ISA/C++/AOT start register;
  its asm-stub byte-offset bug remains an explicitly accepted difference.
  The six related layouts were checked separately; no other path disagrees.
  Ordinary, receiver/named, constructor and derived-super calls reuse existing
  lazy range operands, reference/order/exception and recovery checks.
- Four super-store widths now retain strict super lookup in the existing write
  operations. TreeFlow independently checks class home/receiver identity,
  primitive computed keys and a transitive inert-RHS certificate. Recovery
  reconstructs the same reference phases. Effectful RHS evaluation keeps
  `kSuperStoreOrder`: Ark resolves the super reference later than native JS.
- End-to-end fixtures: **84** complete wide-call records at
  **200/201/256/300/400/800** arguments, including 800-substitution templates,
  and **4** complete instance/static super-store records. **292** executed Node
  cases; all **88** emitted records pass Node syntax. The 800-argument stress
  constructs are separate records; no aggregate family budget was increased.
- Ledger: **156 SupportedVerified / 55 SupportedUnverified / 93 Unmeasured /
  28 NonExecutable**, from **149 / 55 / 100 / 28**. Seven variants moved from
  Unmeasured to Verified in SDK profile **6**; no variant or previously verified
  profile moved backward. The two oracle producers passed and recorded
  occurrence evidence. Ark runtime stays null. Strict event mapping retains
  its mismatches/resource refusals; Node evidence is not an Ark execution pass.
- `grouping_bytecode.py`, both default and O0: **72** exact whole-record matches,
  **16** differences, **0** unverified, per mode. Twelve derived-constructor
  records add es2abc's return-expression undefined check when compiling native
  `return super(...)`; it is unreachable because super commits an object.
  Four super-store records have identical callable bodies and metadata meanings,
  with only physical entity/string offsets shifted. No registers, branches,
  handlers or metadata were normalized to call these passes. See the evidence
  section of [isa-wide-range-calls.md](isa-wide-range-calls.md).
- OLD **ccbad2ad**: both 40-input cohorts export without failures and remain
  **605/620** source / **542/620** previous flags; **zero** regressions, new
  completions or text changes in complete records. Only the source-contract
  label changes to V8. Full build passed. Fixed source suite **65/65**; all
  scale tests **16/16**; ISA **20/20**; focused units **5/5**; touched sweep
  **155/160**, with only the documented `family_source_cli`, `tree_structure`,
  `try_tree`, `class_tree_source`, `try_tree_source` failures. No spelling
  expectations moved; contract-label assertions and raw-lift goldens updated.
- Remaining scope: arrow-super is lifted with its explicit accumulator
  constructor but remains unpublished (default CatchRegionError::kHandlerShape;
  O0 DerivedProjectionError::kProtocol). It needs joint lexical constructor,
  newTarget and initialized-this-cell correspondence with its parent. Object
  literal super methods remain at ObjectBufferError::kShape;
  class home-object evidence is not reused as proof of an object home.
  Unknown computed keys and effectful super RHSs remain typed refusals.
- Evidence: `build/review/isa-r8/`, `build/review/isa-r8-work/`; design:
  [wide range calls](isa-wide-range-calls.md),
  [super stores](isa-super-stores.md). No commit, push or stash.

## ISA coverage7 — tagged templates published (2026-10-22)

GETTEMPLATEOBJECT imm8/imm16 now uses a fresh/private interleaved
raw/cooked/carrier certificate, a typed source template object, and independent
TreeFlow/operand/recovery correspondence. CALLRUNTIME_DEFINEFIELDBYVALUE reuses
the typed own-definition family with an explicit DefineField attribute.
The ordinary call proof preserves the saved tag, receiver, substitution order,
exception exits and result Commit. TV/TRV agreement is independently checked;
raw text is preserved, including invalid escapes with cooked Undefined.
The existing V7 predicate gates publication; no new premise or literal-plan
allocation admission is introduced. Details and pinned citations:
[isa-template-construction.md](isa-template-construction.md).

- Baseline: `da924a32`. Final fresh 40-input comparisons: **605/620 source,
  542/620 previous flags**, no new/lost completions and no text changes to
  previously complete records. No application-source input enters the engine.
- Eight new ABCs complete: SDK default/O0 and forced imm16, plus both widths in
  profiles 4/6. Node syntax/differentials pass: **172 cases**, excluding only
  V7 descriptor enumerability and repeated-site identity. Original ABCs are
  independently decoded by the engine and ark_disasm.
- Ledger: **143/58/103/28 → 149/55/100/28**
  (Verified/Unverified/Unmeasured/NonExecutable), 928 files, 1,358,413
  instructions, no probe failure or backward verified-profile move.
  New transactions supply 1,863 Node attestations, 1,074 exact event round-trip
  matches and 789 null matches; Ark runtime is null.
- Strict grouping_bytecode: **6 pass / 2 differ / 0 unverified**, separately
  at default and O0. Every callable body in the two differing SDK modules is
  exact; only their module-entry function installation order differs. These
  differences remain reported and are not promoted to exact round-trip passes.
- Full build passes. Source-regression final **65/65**; all scale **14/14**
  (including class-self depth800); ISA **18/18**; targeted **5/5**.
  Required touched sweep **219/231**; its 12 failures are the documented
  family_source_cli, tree_structure, try_tree, literal_construct, mixed_literal,
  phased_literal, class_tree_source, literal_closure(+unguarded),
  derived_literal_receiver(+unguarded), and try_tree_source failures.
  The first concurrent regression run had a RichText worker timeout; isolated
  OLD and NEW checks and the full final preset pass. No test assertion was
  weakened. The independent unknown-instruction receiver test now uses
  DYNAMICIMPORT, since GETTEMPLATEOBJECT is modeled.
- Exact construction budgets at 800 quasis: **438,217 bytes / 113,093 work**;
  800 substitutions (801 quasis) use **438,763 bytes / 113,234 work**; one less
  refuses. 200/201/400/800 string and phased-graph boundaries
  are checked. A single SDK tag with 200+ substitutions remains refused at
  WIDE_CALLRANGE's separate pinned execution-path disagreement; the private
  certificate supports that size, and SDK site-count/string scaling completes.
- Evidence: `build/review/isa-r7/`, `build/review/isa-r7-work/` (final-source,
  final-previous, roundtrip, test logs). Updated registry measurements retain
  original fixture hashes. No commit, push or stash.

## ISA coverage6 — RegExp complete; tagged templates unfinished (2026-10-22)

**Item 1 is implemented and measured; item 2 is not implemented.** No
GETTEMPLATEOBJECT production gate is lifted and no template oracle is imported.
The remaining event/certificate boundary is recorded in
[isa-template-construction.md](isa-template-construction.md). This is an
implementation gap, not a new source-language premise.

Both RegExp widths now retain pool pattern identity and typed raw flags through
lifting, SSA, allocation/exception effects and RegExpExpr. Runtime flags are
`dgimsuy` (no `v`), with the runtime bit layout rather than the frontend enum.
An explicit-stack, budgeted Pattern validator refuses invalid or unproven syntax
before native publication. Empty patterns and slash escaping preserve the pinned
source getter. Raw line terminators/lone surrogates retain a precise source-
representation refusal; backreferences/named groups/property escapes stay
unproven. See [isa-regexp.md](isa-regexp.md) for citations and limits.

Eight registered ABCs complete: both widths in profiles 4/6, two intrinsic loop
fixtures, and pinned SDK default/O0 fixtures. They pass Node syntax and 1,342
Node differential cases, including independent identity/lastIndex and a replaced
global RegExp for intrinsic fixtures. Mutated pattern/flags/tokens, malformed
operands and receipt round trips pass. Exact 200/201/400/800 width/depth budgets
pass; at 800 they use 4,026/8,026 admitted bytes and 1,609/4,009 work respectively.

Final ledger `build/review/isa-r6`: **143 Verified / 58 Unverified / 103
Unmeasured / 28 NonExecutable**, 920 ABCs, zero probe failures, no backward
variant/profile moves. Both RegExp variants promote under profiles 4 and 6.
JEQZ imm16, NewObjRange imm16 and TryLdGlobalByName imm16 additionally promote
under profile 6. The oracle has 1,674 Node occurrence rows, 775 matched
recompiled events and 899 null round-trip entries; Ark runtime stays null.

Strict grouping_bytecode per optimization mode: 4 exact / 4 different / 0
unverified fixture records. Factory pairs match exactly. The four loop files
retain explicit differences: private variable/register allocation, O0 snapshots,
number-only induction ToNumeric removal, and SDK module-entry declaration order.
These differences are explained in the note and remain in the reports. The SDK
lowers native regexp syntax to a mutable global RegExp lookup/construction;
original intrinsic-to-SDK event mismatches are never counted as matches.

Verification against **087cf100**:
- Full build passes; new RegExp tests 3/3; source-regression **65/65**;
  **all scale 13/13**; ISA/RegExp **19/19**.
- Touched-area sweep **190/202**. All 12 failures are on the supplied known list:
  family_source_cli, tree_structure, try_tree, literal_construct, mixed_literal,
  phased_literal, class_tree_source, literal_closure_source and its unguarded
  peer, derived_literal_receiver_source and its unguarded peer, try_tree_source.
- Both 40-input cohorts remain **605/620 source** and **542/620 previous**,
  with zero regressions, new completions or text changes to previously complete
  records. No contract label or existing spelling expectation changed.
- Logs, compiler/disassembler hashes, raw diffs and result summaries:
  `build/review/isa-r6-work/regexp/`. Generated JSON remains under build/;
  the generated Markdown ledger is refreshed. No commit/push/stash.

## ISA coverage5 — object rest; requested round unfinished (2026-10-22)

**Only item 1 is implemented.** Item 2 was investigated but has no production
change: the SDK interleaves raw/cooked private-array definitions, then defines
a two-element carrier before GETTEMPLATEOBJECT. Its native template projection
still needs the complete construction/event certificate. Item 3 (RegExp) has
not been started. Neither gate is lifted and neither family gains evidence.
No new source-language premise is assumed.

The existing V7 ObjectRests premise now documents the approved Proxy unwrap in
addition to strict Set versus CreateDataProperty. Raw normal/WIDE register
windows, SSA effects and the intrinsic PatternNonCoercible TypeError now lift.
That TypeError is a pending runtime exception, never a scalar throw of Undefined;
exception/forwarding/completion consumers retain that distinction.

The new ObjectRestPlan derives nullish exclusion from real edge dominance, ordered
Gets and exact exclusion values, use ownership and real exception dispatch. Its
independent verifier re-derives the relation. The retained source surface prints
a native assignment pattern into existing private snapshot bindings, with rest
last. Recovery checks original definitions and effects; the printer checks target
scope, shadowing and capture identity. A computed String snapshot stays at its
original event, and `[(0, snapshot)]` avoids the frontend identifier-spelling bug.
Incorrect keys, numeric/object exclusion domains, effectful duplicate key
evaluation, a missing guard/exception edge or an early observer stay refused.
See [isa-object-rest.md](isa-object-rest.md).

Ten registered ABC records complete (SDK default/O0 plus both historical
profiles), including a real 260-key WIDE fixture. There are **182 registered Node
cases**, plus default/O0 dynamic recompile/re-certification differentials and
200/201/400/800-key source scales. C++ mutations cover guard/key/catch identity,
missing exceptions, omitted/reordered/duplicate certificate members and exact
resource boundaries. At 800 fields, the exact derivation budget is **164,172
bytes / 41,438 work**; one less refuses. Both normal and Before/Commit graphs
are exercised.

Ledger: **134/62/108/28 -> 138/61/105/28** (Verified/Unverified/Unmeasured/
NonExecutable), 912 ABCs and zero probe failures. Both excluded-key widths and
PatternNonCoercible move Unmeasured -> Verified; CreateEmptyArray imm16 moves
Unverified -> Verified. No backward variant/profile movement. Evidence contains
7,289 new Node occurrences, 15 strict event matches and 7,274 unmatched null
round-trip entries; no Ark runtime result is claimed. Generated report:
`build/review/isa-r5/{matrix.md,matrix.json}`.

Strict grouping_bytecode compilation of all ten fixture outputs at default and
O0 reports **0 exact / 10 different / 0 unverified in each mode**, all syntax
checks pass. Differences are retained coercibility guards, the native pattern's
additional inert guard, the intrinsic empty-pattern TypeError arm, conservative
key/result temporaries, and module/creation-binding metadata. They are **not**
normalized into passes. The dynamic source oracle's es2abc identifier-key bug
is recorded separately; emitted default/O0 ABCs independently re-certify and
pass the differential with the actual key value. Detailed raw comparisons are
in `build/review/isa-r5-work/rest/strict-all/`.

Against wtbase **f060cb25**, cohorts remain **605/620 source / 542/620 previous**;
no regressions, new completions or source-text changes. Full build and
`git diff --check` pass. Final test results are recorded in
`build/review/isa-r5-work/rest/{acceptance.json,*.xml}`: source-regression
**65/65**, all scales **12/12**, ISA **16/16**, touched sweep **208/215**. The
seven failures are the documented pre-existing family_source_cli, tree_structure,
try_tree, phased_literal, class_tree_source, phased_arm_selection_source and
try_tree_source. New object-rest tests pass. No existing printed-spelling
expectation changes are needed: all previously complete source is identical.
No commit/push/stash.

## ISA coverage4 — private object spread (partial, 2026-10-22)

Against **fdf1152b**: **134 Verified / 62 Unverified / 108 Unmeasured / 28
NonExecutable**, from **132 / 62 / 110 / 28**. Only current and deprecated
COPYDATAPROPERTIES move, independently in profiles 12.0.6 and 24.0.0; no
variant/profile moves backwards. The ledger measures 902 ABCs with no probe
failures. See [the round note](isa-coverage-round4.md).

V7 object spread now consumes the existing private LiteralPlan through raw/value
IR, normal-result identity, source syntax, TreeFlow and joint recovery. Copying
retains a distinct effect/Commit/exception action; it is not a pure alias.
Discarded spreads retain callbacks. Unknown/escaping targets and previous
contracts keep typed refusals. No new source-language premise is introduced.

Six complete fixture records (two SDK default/O0, four constructed), **118 Node
cases**, syntax **6/6**, fresh/protocol/premise mutations and 200/201/400/800
copy/block-split exact budget tests. The new evidence producer imports **230 Node
occurrences**, **120** matched round-trip occurrences and **110** null round-trip
entries. Ark runtime remains null. Approved accessor/descriptor differences are
explicit provenance exclusions, not runtime passes.

`grouping_bytecode.py` in each compiler mode reports **4 exact / 2 different /
0 unverified**. All **48/48 per-method comparisons** across both modes are exact;
the two SDK records differ only in literal-table ordering/offsets. No instruction,
register, branch or handler normalization is used. Recovery changes declarations
and names, so the grouping-only token checker correctly rejects all six pairs;
these are not claimed as grouping passes.

Final full build passed. Fixed source regression **65/65** (rerun after fixture
setup), all scale **11/11**, ISA **15/15**, new spread targets **3/3**. Required
area sweep **209/221**: the 12 failures are the documented family CLI,
tree/try, class-tree, literal construction/closure/receiver and phased/mixed
literal failures. An extra all-source sweep was stopped at its unrelated slow
navigation-graph shards after the required area sweep completed; it is not
counted as a completed suite. Both cohort
complete counts stay **605/620** and **542/620**; all complete text and all 80
manifests are byte-identical. Peak decompiler RSS across 80 runs is **42,434,560
bytes** (Darwin wait4). Artifacts: `build/review/isa-r4` and
`build/review/isa-r4-work`.

Remaining: tagged-template construction/recovery, object rest, the super-store,
RegExp/proto/throw and remaining lift-ok families, and generator expansion. The
object-rest runtime additionally unwraps Proxy targets (`runtime_stubs-inl.h:
2642–2648`), which is outside the approved Set/CreateDataProperty difference;
arbitrary Proxy sources stay refused. No claim of full round-4 completion.

## ISA coverage3 — V7 and owner-bound frame/property evidence (partial, 2026-10-22)

Against **cbc9389b**: ledger **117/62/125/28 → 132/62/110/28** (Verified /
Unverified / Unmeasured / NonExecutable), 15 promotions, no backwards movement
at variant or profile level, 896 measured ABCs and all 332 variants observed.
The four user-approved predicates are independently versioned in V7; V1–V6 keep
their meanings. Only new.target recovery is consumed in this partial round.
Tagged-template / object-spread / object-rest construction certificates remain
unfinished. The [round note](isa-coverage-round3.md) lists all moved rows and
remaining gates; [language-source.md](language-source.md) records the exact
2026-10-22 approvals and pinned citations.

Eight implicit-this property variants now have typed raw/value semantics and
independent owner/key/strict-store/event verification through existing member
Get/Set/recovery. Explicit new-target instructions and ABI entry values have
separate owner-bound origins; unused explicit instructions retain an invocation
frame-read event so V7 cannot be bypassed. Arrow/module contexts keep typed
refusals. Existing LDTHIS/LDFUNCTION and four other lift-ok forms gain complete
constructed fixtures. No production fixture/name dispatch or new premise.

32 complete fixture records (30 constructed, two SDK default/O0), **244 Node
cases**, node --check **32/32**, premise/owner/key mutations and 200/201/400/800
exact byte/work boundaries. SDK disassembly and engine decoding both pass.
New oracle import: **241 Node occurrences, 31 strict round-trip event matches**;
210 unmatched events retain null, Ark runtime stays null. Strict source-reference
versus recovered compilation, both modes: **30 exact / 2 different / 0 unverified**.
Only the LDFUNCTION oracle's module read versus the recovered immutable self
read differs; the latter directly matches the original frame function. All
instructions/registers/handlers remain unnormalized. The grouping-only token
checker rejects all 32 general recovery pairs, not counted as semantic passes.

Both fresh 40-input cohorts versus wtbase cbc9389b: **605/620 source, 542/620
previous**, no new completions, regressions or complete-source text changes.
All 80 manifests are otherwise identical after removing only source_contract
labels; source labels change V6→V7 and previous flags stay unchanged. Full build
passes; source-regression **65/65**, all scale **11/11**, ISA **14/14**, focused
**5/5** plus property-receiver **1/1**. Final sweep **166/171**: only documented
family_source_cli, tree_structure, try_tree, class_tree_source, try_tree_source.
The old property-receiver unsupported witness was LDNEWTARGET: it is now a
positive alias-preserving test; an actual unsupported GETTEMPLATEOBJECT encoding
retains the negative barrier test. No behavioral assertion was removed.

At 800, new-target tree construction admits **1,127,155 bytes / 162,643 work**;
implicit-this reads admit **1,240,855 / 177,053**, split blocks **1,511,300 /
214,776**; each immediate smaller boundary refuses. Full recovery kernel RSS
across 80 sequential cohort runs peaks at **40,583,168 bytes** (Darwin wait4).
`grep -rn language_source_v6 tests tools src` is empty; the historical serializer
in include/ intentionally preserves V6. No commit, push or stash; unrelated
sample.tar.gz untouched. Generated large JSON remains under build/review/isa-r3/.

## ISA coverage2 — super reads, BigInt and wide oracles (partial, 2026-10-21)

Against ef018a26: **95/72/137/28 → 117/62/125/28** (Verified / Unverified /
Unmeasured / NonExecutable). **22 variants promoted**, none backward at variant
or profile level; all 332 observed over 864 inputs. Nine of the 25 requested
lift-ok encodings now verify; sixteen remain gated. Production adds typed
computed-super reads with independently checked home/receiver/primitive-key
order, and typed BigInt pool literals with linear prepaid syntax validation.
No contract change, no LDNEWTARGET code, no ordinary member-update admission for
super. The [round note](isa-coverage-round2.md) contains the exact moved list,
pinned citations, restrictions and unfinished families. Generated table:
[isa-coverage.md](isa-coverage.md); JSON is untracked under build/review/isa-r2/.

20 SDK default/O0 fixtures: **13 complete / 7 measured optimized refusals**;
**107 Node cases**, seven observed source/dependency mutants. Only complete
exports supply the strict occurrence writer. Lazy imports are tested with
already-initialized dependencies and that timing exclusion is explicit. Ark
runtime remains null. Strict SDK recompile comparisons in each optimization
mode: **7 exact records / 6 different / 0 unverified**; **38 exact method bodies /
5 different**. All differences are retained and explained (private lexical env,
derived-return checks, pure constant-key loads, equivalent iterator control,
and pool offsets); none is silently accepted by normalization. The generic
parenthesis token checker is inapplicable to recovered renaming/control and its
13 rejects are reported, not semantic passes.

Fresh 40-input cohorts: **605/620 source, 542/620 previous**, zero new
completions, regressions or complete-text changes. Full build passes;
source-regression **65/65**; all scale **11/11**; ISA **13/13** after updating the
explicit object-lookup raw payload in historical snapshots; focused **6/6** and
final super/pool **2/2**. Touched sweep **189/201**: only already-listed
family_source_cli, tree_structure, try_tree, literal_construct, mixed_literal,
phased_literal, class_tree_source, literal_closure/unguarded_literal_closure,
derived_literal_receiver/unguarded_derived_literal_receiver, try_tree_source.
Full recovery kernel peak RSS over both cohorts: **41,107,456 bytes**; raw
probe peak **42,352,640 bytes**. Exact budgets and block variants cover
200/201/400/800. No previous printed expectations weakened; complete text is
unchanged. No commit/push/stash; unrelated sample.tar.gz untouched.

**Decision candidates, not assumptions:** template arrays have non-enumerable
indexes and raw-array-identity caching; object spread copies descriptors;
object rest uses strict Set instead of CreateDataProperty; LDNEWTARGET differs
between fatal/no-op interpreters and AOT. See cited questions in the round note.
This does not complete the remaining this/super-store, RegExp, prototype,
throw-source, or remaining sixteen lift-ok recovery items.

## ISA coverage1 — oracle importer and indexed accesses (partial,2026-10-21)

Against a964be2a, measured ledger moves **148/156/0/28 →137/72/95/28**
(Unmeasured / SupportedUnverified / SupportedVerified / NonExecutable). No
backward movement. All332 variants remain observed.95 display rows now have
actual occurrence oracles in profile24;12 also verify in12.0.6. Other profiles
keep their own state. The generated table is [isa-coverage.md](isa-coverage.md);
full changes/profile identities are under build/review/isa-r1/.

The test-only writer/importer hooks11 existing/new differential suites and
checks immutable artifacts, exact ABC/profile/record/method/PC, current raw lift,
complete recovery and non-skipped CTest success. Node and SDK event-family
round-trip evidence stay separate; Ark runtime remains null. Multi-record tests
explicitly name tested records. Resources are bounded; exhaustion never proves
an oracle. Production adds allocation-free typed indexed Get and strict Set
lifting (current narrow/imm16/wide plus deprecated register-base Get), reusing
existing property/source/recovery checks. Own definitions remain distinct.

**The requested whole round is not complete:**4/29 lift-ok targets verify
(XOR,EXP,wide new-range,wide super-range);25 remain Unmeasured. Seven newly
lifted index encodings also verify. Other requested this/super, literal/cache,
spread/rest and throw families are not implemented. LDNEWTARGET has fatal/NOP/
AOT-new-target execution-path disagreement and keeps its typed refusal. No new
premise, no contract bump, no publication or ownership gate weakened.

Fresh cohorts: **605/620 source,542/620 previous**, no new completions,
regressions or byte changes in previously complete source. Full build passes;
source regression65/65; all scale11/11; ISA11/11; touched sweep211/216, only
known family_source_cli/tree_structure/try_tree/class_tree_source/try_tree_source
failures.20 new complete fixture exports pass syntax/274 Node cases and14
observed index mutants. Strict SDK comparison is18 exact/2 different/0
unverified in each optimization mode; the2 differences are existing
`return super(...)` lowering, retained and explained, never called exact passes.
See [isa-occurrence-oracles.md](isa-occurrence-oracles.md) for evidence, budgets,
round-trip mismatches, remaining variants and the string-export adaptation.
No commit/push/stash. The unrelated sample.tar.gz remains untouched.

## Member-update scale regression — partial round (2026-10-21)

Priority regression fixed against `7003dce3`: **all11 scale tests pass**, including
class_self_initialization_scale_test / nested_members800, without increasing any
budget. The decisive regression was MemberMutationExpr increasing every ExprNode
from48 to56 bytes. A typed increment/compound-with-RHS alternative restores48;
a static assertion protects the arena width. Discovery now prepays by actual
Get/Set candidates and takes no heap allocation for a forced-unmet reference
without a matching pair. Empty/per-family evaluation plans retain a nullable
immutable shared owner; verification still independently recomputes the proof.

Full build passes; source-regression **65/65**; requested exact-budget tests
**5/5**; non-scale sweep **208/213** (only the five documented failures).
Member-update fixtures: **5,852 Node differentials / 8 observed mutants**;
strict SDK old/new comparison **3/3 each at default and O0**, no differences or
unverified fixture exports. Both cohorts remain **605/620 source**, **542/620
previous flags**, with zero text/status/manifest-record drift.

**The stored-instance-initializer work is unfinished:** o32/51260 still refuses
CreationContextError::kKind at m51746 / creation51442 PC40. A fresh constructor
probe also exposes unsupported CALLINIT at m51713 PC12. No creation-kind gate
was weakened, no new field output was published, and Hypium cleanup was not
attempted. See [member-update-storage.md](member-update-storage.md) for the
before/after800 cost table, evidence and remaining cross-method recovery work.

Correction to the previous checkpoint: reproducing nested_members800 on a
baseline did not make it an accepted pre-existing failure. The cc bisect to
24b01ff0 is acknowledged; the regression is now fixed and included in every
round's scale acceptance. Scratch: build/review/scale-stored-init/.

## Class initializer composition — partial checkpoint (2026-10-21)

Against `8f50e7e8`, **o25/40458 CustomScanViewModel completes** in both flag
sets: **605/620 --language-source**, **542/620 previous flags**. No regressions
and no byte changes to previously complete source. Only o25/40458 and
o32/15324 manifests change. No contract bump or ISA admission.

The combined class projection now consumes the independently proven member
installation corridor before static initialization. A shared creator projection
avoids per-class CFG rescans; layout/printer carry original installation IDs and
creator/evaluation verifiers recompute them. A separate independently checked
private-receiver certificate permits an uncaptured static initializer's RHS
calls while its fresh class receiver remains unobserved; closed-field successes
keep their first path, and failed-attempt costs are charged before fallback.

**This round's original three-record goal is not complete.** Hypium passes
ClassSelfOrder and stops in m15918, Try1 PC283/H308, at MultipleExits; the close
probe identifies per-iteration cleanup/dispatch coverage at PC84→H259→H265.
ArgumentMatchers still refuses the stored instance-initializer role at
m51746 / creation51442 PC40 (CreationContextError::kKind). Its CALLINIT and
native per-construction field projection remain unimplemented. Parked42397 and
46008 were not changed.

Full build passes; source-regression **65/65**; new tests **3/3**; requested
sweep **215/221**. Five failures are on the documented list. The additional
class_self_initialization_scale nested_members800 failure is reproduced on
both old/new binaries with the same FamilyEnclosureError::kResourceLimit.
The five other failures were also reproduced with baseline binaries. New tests
cover mutations/copies/block splits and 200/201/400/800 exact budgets; real
compiler fixtures have **56 passing engine-output Node differentials**.
Target syntax checks pass. SDK recompilation of the complete target has all33
methods; O0 **18/33 bodies exact**, including static_initializer; default0/33.
Non-identical bodies and refused fixture variants are explicitly separated
from exact comparisons, with raw diffs retained.

See [class-initializer-composition.md](class-initializer-composition.md) for
bytecode diagnosis, semantics, per-method SDK differences, remaining work and
scratch evidence under `build/review/class-initializers/`. No commit/push/stash.

## Native arguments V6; remaining nested/sequential close gates (2026-10-21)

- Baseline wtbase **80b4030a**. **A completes:** o32/52417 (`stub`, m52655) and
  o32/53454 (nested `f`, m53795). **B remains incomplete:** 42397 and46008 retain
  their original kMultipleExits first causes. No commit/push/stash performed.
- The user-approved 2026-10-21 `NativeArguments()` predicate is versioned as
  **LanguageSourceV6**. CLI source output selects V6; V1–V5 and previous flags
  are unchanged. The accepted difference is only the own non-configurable
  throwing `caller` accessor and its reflective consequences. No APPLY premise
  was widened: the published use is ordinary `action.apply(this, snapshot)`.
- A prepaid native-entry certificate proves own-frame/non-arrow ownership,
  a unique unreentered prefix before observable events, original parameter
  correspondence through copies, and one snapshot identity per invocation.
  Projected initialized default formals are not incoming arguments. Independent
  semantic/structure checks re-derive the proof and reject shadowing. The
  existing snapshot's original event/conditional inputs/exception exits remain;
  only a typed native-entry source form replaces the exact factory spelling.
- Private-state liveness now follows normal-Commit scalar copies until kill or
  observation; live returns/calls/branches still refuse. The dead753 restore in
  m42717 is no longer a live-out. All four nested copies pass that obligation,
  but Try4/read705 and throw-body dispatch705/480 still need correlated
  closed-state/payload/destination propagation. In m47128,717 still needs the
  fresh-iteration scope exit at POP874 → rethrow875 → H880. Neither unproved
  route is admitted as inert forwarding. See [o32-cluster.md](o32-cluster.md).
- Both 40-input cohorts: **604/620 source** (was602), **541/620 previous**;
  zero regressions and zero text changes in previous complete records. After
  version-label normalization the only changed manifest records are52417/53454.
  The helper's1007 denominator includes387 skipped structural records.
- Full build succeeds. Source regression **65/65**; targeted native/contract/
  boundary/round-trip checks **8/8**; expectation-census extras **8/8**. Requested expanded sweep **247/255**, with
  eight known failures: family_source_cli, tree_structure, try_tree,
  class_tree_source, try_tree_source, snapshot_syntax(+source), async_semantics.
  Six reproduce via wtbase CTest; the other two reproduce with the same current
  test commands pointed at wtbase binaries. No new failure is classified away.
- Node: **38** constructed plus **24** packaged-original differential cases;
  both new records pass node --check. Tests cover ordinary escape, apply,
  lengths/indexes, repeated identity, parameter mutation, named descendant
  capture, receiver, throws and separate invocations. Only caller observation
  is excluded, explicitly. Wrong owner/input/certificate/shadow/prefix/reentry,
  private-copy live-out mutations and200/201/400/800 exact budgets pass.
- SDK round-trip retains **6 GETUNMAPPEDARGS at both levels** and both emitted
  ABCs re-import complete. Exact method equality is **7/8 default**, **4/8 O0**;
  no register/branch/handler normalization. Diffs preserve the renamed capture
  guard-name string/pool relocation, O0 scalar copies/registers and an unused
  formal store. Full explanation: [argument-snapshots.md](argument-snapshots.md).
- Evidence: `build/review/native-arguments/` (cohorts, comparison and manifest
  census, build/source-regression/sweep/targeted logs, original-record Node
  traces, nested/sequential probes, SDK hashes and raw roundtrip3 diffs).

## o32 Group B: async loop completion; nested/sequential still gated (2026-10-21)

- Baseline wtbase **7c4c6912**, HEAD **07c6c665**. **Partial round: o32/23058
  completes; o32/42397 and46008 do not.** Group A code remains untouched.
- ExceptionFlow retains charged owner-proven AwaitSites. A generic raw-event
  semantic owner replays the same native-await effects in completion_relation
  and close_boundary; unused/malformed sites refuse. RawEventGraph remains
  independent of AwaitRegion and the Round78 fast/query order is unchanged.
- Verified success-edge iteration bindings have a prepaid ValueId alias index,
  separate from private protocol values. Their lifetime is iteration-scoped;
  ordinary phase-corridor fusion cannot promote it to invocation scope. Operand
  checking resolves the actual loop symbol, and recovery independently rebuilds
  the index from original commits. No fabricated expressions or initialized cells.
- The record publishes all six async event methods. Its source is checked by
  Node and compared with the packaged original in360 differential cases.
  New/existing fixture scripts add60/865/756 cases covering async rejection,
  synchronous throws, iterator close priority/receiver and microtasks. Mutation,
  layout/register,200/201/400/800 and exact-budget tests pass.
- SDK default: whole fixture and2/2 methods byte-identical. O0:1/2 methods exact;
  scalar declaration/transport/register/backedge differences retained in diffs,
  with the recompiled close/evaluation proof passing. Default standalone async
  re-import still has its existing kAwait limitation; exact assembly equality
  is reported separately. Compiler/disassembler hashes/options are pinned.
- Full build passed; serial fixed suite **65/65**; focused tests **13/13**;
  publication refresh **4/4**; required sweep **227/233**, only known
  family_source_cli, tree_structure, try_tree, class_tree_source,
  try_tree_source and async_semantics failures. Obsolete refusal assertions in
  async_failure, for_of_multiple and for_of_user_try now require publication
  plus differentials. No printer change.
- Both40-input cohorts vs wtbase: **602/620** source (was601), **541/620**
  previous flags; zero regressions and zero prior-complete text changes.
  Manifest-record changes: only source o32/23058. OS peak CLI RSS **44,269,568**
  bytes across80 runs; four-engine+wrapper bound **246,546,432** bytes.
- Remaining B work is implementation, not a new premise: nested failures need
  correlated forwarding through already-closed inner/outer handlers; sequential
  cleanup needs environment-pop/fresh per-iteration source-scope correspondence.
  Experimental incomplete admissions are kept out of production. See
  [for-of-remaining-close.md](for-of-remaining-close.md) and
  `build/review/o32-groupb/`. No commit, push or stash.


## o32 groups 2 + 3: native arguments premise boundary (2026-10-21)

- HEAD **07c6c665**, wtbase **7c4c6912**. No production change. The single,
  entry-time, strict non-arrow proposal addresses argument values and identity,
  but the pinned runtime additionally installs an own non-configurable throwing
  `caller` accessor. Standard strict arguments has no own `caller`; a fresh
  Node probe confirms the descriptor/own-key/read difference.
- Verified interpreter, runtime factory, accessor initialization and compiled
  stub source. Freshly decoded target methods 52655/53795 (snapshot PC6), and
  compiled/disassembled minimal `return arguments` / `this.params = arguments`
  fixtures with the SDK. Native source recompiles to GETUNMAPPEDARGS, which
  supports Ark round-trip fidelity, not standard-JS descriptor equivalence.
- Stopped at the user's explicit new-premise boundary. No fabricated host
  factory, no native-arguments admission, no work on group B. No new build,
  suite/cohort run or completion is claimed; the reviewed baseline remains
  **601/620** source / **541/620** previous flags. Details and evidence commands:
  [argument-snapshots.md](argument-snapshots.md#entry-time-native-arguments-checkpoint-2026-10-21),
  `build/review/o32-groups23/`. No commit/push/stash.

## o32 cluster: enumeration / retained-selection composition (2026-10-21)

- OLD/wtbase **f497690f**. Fresh bytecode-only census covers the eleven listed
  records (the prompt's count of ten omits one). Completed **38853 DeepTypeUtils**
  and **40109 assertDeepEquals**; the other nine first refusals are unchanged.
  Full census, risk/yield ranking, original/recovered method comparison and
  remaining obligations: [o32-cluster.md](o32-cluster.md).
- Compose the existing for-in and sealed for-of proofs: supply the immutable
  protocol input to every independent check and borrow a transparent forwarding
  route only when its original dispatch/payload/destination and topology agree.
  A typed owner prevents duplicate ownership of the already-projected handler.
  TreeFlow and both recovery routes recheck the original entries.
- Consume already-proven normal retained selections in conditional decision
  prefixes. To finish the same record's later `isEqualSet`, index actual native
  loop enclosures for inner break/continue and retain a typed Number-only
  ToNumeric identity with conditional exception/provenance correspondence.
  No fabricated source action/ExprId, no new premise, no printer changes.
  Prepaid indexes and existing sparse propagation retain O((V+E) log V) work.
- Cohorts: previous **541 → 541/620**, source **599 → 601/620**, **zero**
  regressions and **zero** changes to previously complete text. Both new files
  pass `node --check`. Four real SDK fixtures plus the existing context fixture
  pass **338** Node differential cases (values, exceptions, receivers, effect
  order and close priority). Negative mutations, copy/register/block-split
  variants and 200/201/400/800 exact byte/work boundaries pass.
- SDK source/recovered fixture comparison at default and O0: all **16** compiler
  and disassembler invocations succeed after the same identifier-export-alias
  adaptation is applied independently to each side. Strict record comparison
  reports **0 equal /4 different /0 unverified per mode**, not equality passes;
  per-method census is **4 equal /6 different per mode**. Raw differences in
  private locals/phi copies, scope names/guards, loop form and inert branch
  routing are explained in the design note. No bytecode normalization or
  acceptance allowance was added; no Ark-runtime execution is claimed.
- Full build passes. Serial source-regression **65/65**; new/extended targets
  **11/11**; touched-area/tree/flow/recovery/CLI/receipt/manifest sweep **208/216**.
  All eight failures reproduce against OLD: family_source_cli, logical_regions
  (+source), tree_structure, try_tree, class_tree_source,
  phased_arm_selection_source and try_tree_source. Only the now-complete
  iteration-context refusal expectation changes, replaced by a differential.
  OS peak RSS per CLI stays below **42.7 MB** across both 40-input runs; the
  conservative sum of four largest CLI peaks is below **156 MB**, plus below
  **70 MB** for the four measurement wrappers. Evidence:
  `build/review/o32-cluster/`. No commit/push/stash.

## Readable output slice 3: certified statement cleanup (2026-10-21)

- OLD **40ed813b**. Added a printer-only `ReadableStatements` certificate and
  independent recomputation after the existing binding/nullish/loop plans.
  It consumes OriginalFlow guarded-read/initialized-guard evidence plus the
  whole RHS effect summary. No engine proof, contract or publication gate is
  loosened; policy remains **PrinterPolicy::kReadableV1**.
- Source cohort: **142** adjacent bare-read/store sites in **46** complete files;
  **106** redundant reads removed in **43** files, **36** conservative residual /
  composed occurrences retained. Effectful/throwing RHS and lazy module reads
  remain guarded. Empty-branch cleanup removes **29** empty elses and inverts
  **201** empty consequents. The native switch loses **7** break labels and its
  one unused switch label. No discriminant snapshot qualifies in the cohort.
- Complete sets unchanged: source **599/620**, previous **541/620**; **0**
  regressions or new completions. Text changes are intentional: source **107**
  complete files, previous **83**. Acorn/token checks pass **107/107** and
  **83/83**; Node syntax checks pass all changed files (one Ark lazy-import
  file uses a token/offset-preserving JS shadow, never for SDK input).
- SDK, default: source **12 identical / 95 approved / 0 differ / 0 unverified**;
  previous **12 / 71 / 0 / 0**. O0: source **0 / 107 / 0 / 0**, previous
  **0 / 83 / 0 / 0**. Each approved difference exactly matches a third SDK
  compilation of OLD with only independently AST-derived statement edits.
  Registers, branches, handlers and metadata are never normalized. Reports
  list each changed method and its approved rewrite classes.
- Paired samples also preserve **80/80** complete records: **2** changed files,
  **3** inverted empty arms; token/Node checks **2/2** and SDK **0 identical /
  2 approved / 0 differ / 0 unverified** at both optimizations.
- Full build succeeds. Source-regression **65/65**; new/extended readable unit,
  token and SDK-witness tests **3/3**. Requested sweep **147/159**, with **12**
  known pre-existing failures reproduced against OLD (ten via wtbase CTest,
  family/class CLI by their original commands). The only changed existing
  spelling expectation is `binding_initializer.mjs`: assert the inverted
  predicate and the single-return arm before deleting that return in its
  behavioral mutant. No differential/mutation assertion is weakened.
- The resource tests cover **200/201/400/800** exact byte/work boundaries and
  one-less refusal. Guard/catch/reference/scope identities stay intact; omitted
  text keeps source-map boundaries and counting/real sinks share the plan.
- Constructor/callee/selection snapshot removal is **deferred**, with the
  required joint invocation projection documented in
  [readable-statements.md](readable-statements.md). TimeUtils's retained DayInfo
  and phi assignments are unchanged. Evidence and raw SDK diffs:
  `build/review/readable3/`. No commit/push/stash performed.

## Staged call-field forests; TimeUtils complete (2026-10-21)

- Baseline/OLD **2a0ca2a8**. Added `LiteralFields` derivation and independent
  verification over the existing private LiteralPlan, selected-arm/constructor
  forests and checked binding reads. Prefix snapshots and native conditional
  assignments execute inside their original field, after the saved member
  callee and before its single invocation. Allocation exclusion, non-escape,
  original phi/Commit identity and catch-copy/order checks remain mandatory.
  No new premise or sample-specific admission.
- **o5/28303 m28799 completes**. PC642's object was only the first of three
  staged arguments; all three now verify through tree/operand/recovery. Fixed
  selected-arm anchor mapping through `SourceBlock` for projected for-of
  control, and construct retained conditional assignments at their proven join
  before lowering the containing object. `tree_failure_cli_test` now checks
  actual CLI/manifest completion and exact published-source identity.
- **o36/11209** passes the captured-this activation gap in getVideoProfile
  m12561 (store PC12, closure creation PC187, m11413 read PC29). The shared
  cyclic dominance index now includes completed stores even when the creator
  itself has no local load. Its next refusal is m12194 `initCamera`,
  `PhasedMethodError::kControl > ExceptionControlError::kCrossEntry` (3), at
  the independent compound-decision shared-arm/continuation check. This
  remains typed; no control ownership check is relaxed.
- Final 40-input cohorts: previous flags **541/620**, source **599/620**
  (**+1**, TimeUtils). Zero regressions and zero text changes to all previously
  complete records. Only o5 and o36 manifest rows change. New output passes
  `node --check`.
- Full build passes; **65/65** source-regression; **5/5** new tests; touched
  sweep **285/305**, with the same 20 pre-existing failures reproduced on OLD
  (18 via CTest, two by their OLD-binary commands). Node differentials cover
  **440** field/for-of scenarios and **24** captured-loop scenarios, with eight
  behavioral mutations. A separate early-TDZ closure fixture remains refused
  at the existing expression-ownership boundary, not counted as published.
- Real SDK round-trips: three fixtures, default/O0, **18 method pairs**;
  six identical entry methods and twelve unnormalized source-normal-form
  differences (private snapshot/phi storage, binding names, Boolean branch and
  protocol register/label layout). Calls/receivers, field definitions, guards
  and catch/close traces are independently checked; no normalization is counted
  as bytecode equality. Compiler/disassembler hashes and all differences are
  retained in `build/review/staged-fields/roundtrip-verified/`.
  Strict `grouping_bytecode.py` also ran: 3 differing records per optimization
  level, no unverified compilation, 3/3 Node syntax checks. This is a documented
  non-equality result for original/recovered normal forms, not a grouping pass.
- Exact 200/201/400/800 budgets and mutations pass. Actual unit RSS 50.2 MB;
  four-child-plus-parent cohort upper bounds 175.3 MB / 164.5 MB. Evidence,
  original/recovered excerpts and the o36 follow-up design:
  [staged-call-field-forests.md](staged-call-field-forests.md).


## Guarded captured PutValue; o26/4515 complete (2026-10-21)

- Baseline/OLD worktree **168ad183**. Added `guarded_stores` derivation and
  independent verification: original incoming environment/slot, stored SSA
  input, successful guard Commit dominance, an effect-free interval and the
  original catch destination. The verifier rebuilds guard/environment/effect
  facts from immutable inputs. Only certified stores carry SourceAccess under
  the existing SourceTdz contract; uncovered writes still join as Language.
  No new premise or initialized capture is assumed. The native `let` remains
  at its original first-initialization point, with original TDZ reads retained.
- **o26/4515 completes** under language-source. Its first refusal was m4696
  PC254/working251, CaptureCellError::kInput > CaptureError::kScope >
  ScopeError::kInitialization. Once those writes verify, m8331 exposes a
  guarded shared-decision prefix; its tree consumer now schedules the native
  read at the original guard, with independent TreeFlow correspondence.
- **o5/28303 remains precisely at m28799 PC642**, call241/property102,
  kNotInline > kRoot > kCrossRegionValue. The saved callee is op102 PC262/v526,
  before staged allocation104 PC268. The missing argument proof covers all four
  field forests: retained guarded receiver113/114, call130, constructor174 with
  two selection arguments, and call231/selection233 -> definition237. An
  incomplete last-selection-only experiment was removed. No production
  allocation/reference restriction is loosened. This is still a premise-free
  implementation gap, not a new user decision; the full ordered forest remains
  future work. The exact IR and next obligations are recorded in
  [guarded-call-references.md](guarded-call-references.md).
- Both 40-input comparisons against OLD: **541/620 -> 541/620** previous flags,
  **597/620 -> 598/620** language-source; **0 regressions / 0 already-complete
  text changes**. Previous manifests are byte-equivalent as JSON objects; only
  source o26/4515 changes (status/source/contract and entry/method position
  maps). Four-child-plus-parent conservative RSS bounds are **168,017,920
  bytes** previous / **174,899,200 bytes** source. New output passes Node syntax.
- Full build passes; serial source-regression **65/65**; focused tests **6/6**.
  Requested sweep **241/255**. All 14 failures reproduce against wtbase:
  tree_structure, try_tree, try_tree_source, unguarded_derived_cells,
  unguarded_literal_closure, unguarded_derived_literal_receiver,
  captured_receiver, unguarded_captured_receiver, unguarded_forwarded_receiver,
  reversed_initialization_captured_receiver, and the two unguarded reversed
  initialization receiver tests; plus family_source_cli and class_tree_source
  (not registered there, reproduced by their commands with baseline binaries).
  The initial sweep also found two old refusal expectations, decision_guard
  and phased_guarded_captures; they now assert verified completion with guard
  mutations / a Node differential, retaining the previous-contract refusal.
- New real es2abc fixture: early TDZ reader/writer, later initialized writes,
  nested closures and a catch around the store. **4 Node scenarios / 3 observed
  mutations**, plus an explicitly equivalent guard-removal control (native
  PutValue itself still checks TDZ). The published `onAudioInterrupt` callback
  separately matches its evaluation-only original source in **42 Node
  scenarios**. The engine consumes ABC only. Copies/block splits, wrong slot,
  depth/input/handler, missing/duplicate guard membership, an intervening effect
  or store, and exact byte/work limits are tested at **200/201/400/800**.
  The isolated 800-store builder plus fresh verifier costs **7,789,723 bytes /
  3,112,454 work**; the method shares its prepaid indexes and stays O(N log N).
- Recompiled fixture via grouping_bytecode.py: **0 exact / 2 differ / 0
  unverified** at default/O0, all compilation and disassembly successful.
  Differences are not normalized: retained TDZ reads add native assignment
  guards; existing anonymous-function name preservation, decision temporaries,
  register/IC allocation and literal/scope metadata also differ. See the
  [fixture README](../../../tests/integration/fixtures/guarded_stores/README.md)
  for the complete accounting and pinned compiler hashes. The full new o26
  record also recompiles at both settings; its callback retains seven stores,
  two catch regions and the async protocol counts, while the three isPlaying
  guards become six (original guards plus native PutValue). This is semantic
  evidence, **not strict bytecode/token equality**. Scratch commands, raw
  disassemblies, diffs, budgets and logs: `build/review/guarded-finish/`.
- No commit, push or stash. Unrelated `sample.tar.gz` left untouched.

## Guarded-call original-event composition (2026-10-21)

- Baseline/wtbase **24b01ff0**. Fresh ABC-only evidence confirms that
  o5/28303 m28799's PC56/58 pair is the captured TimeUtils **TDZ/Hole guard**;
  Use257 actually observes the retained PC86 call result as the PC610 indexed
  read's base. It is not optional chaining and that call is not replayed.
- Implemented the local composition gap: original throwing-event summaries and
  selection-join boundaries survive nonthrowing transports. Old composition
  runs first; only unmet member References seed the new pass. Every original
  throw keeps its dispatch/pre-throw state; catch staging, unique-use, order,
  saved callee/receiver, allocation exclusions and selection ownership remain
  independently checked in evaluation/TreeFlow/recovery. No new premise.
- **PC620 now verifies**. The exact next refusal is **m28799 PC642**, call241 /
  property102: FunctionTreeError::kExpression > ExpressionError::kUnsupportedOperation
  > CallPlanError::kReference > CallReferenceError::kNotInline >
  EvaluationKind::kRoot > TemporaryReason::kCrossRegionValue. The outer saved
  member consumes a staged object containing the earlier result; no
  GuardedCallError leaf remains. tree_failure.mjs pins this next obligation.
- **o26/4515 remains unchanged**: m4696 originalPC254/working251,
  CaptureCellError::kInput > CaptureError::kScope > ScopeError::kInitialization.
  This is incoming lexical slot2 (`isPlaying`), not a STMODULEVAR/export reorder.
  The store has an original Hole guard (read242/guard244; other stores273/611
  also have guarded reads). Forwarding still requires Language initialization
  at closure creation, before module-entry store618. A separate all-writes
  guarded-store/PutValue correspondence is needed; no callback timing or
  initialized capture is assumed. Design and exact source/storage evidence:
  [guarded-call-references.md](guarded-call-references.md).
- Both 40-input comparisons: **541/620 -> 541/620** previous flags and
  **597/620 -> 597/620** language-source; **0 regressions, 0 complete-text drift**.
  Only o5/28303's source-contract manifest changes; previous manifests are all
  identical. No newly complete exploration record. Conservative four-child +
  parent RSS bounds: **178,257,920 bytes** source / **166,805,504 bytes** previous.
- Full build passes. Targeted tests **6/6**. Requested sweep **235/247**;
  remaining 12 are the documented family_source_cli, tree_structure, try_tree,
  class_tree_source, try_tree_source, unguarded_derived_cells,
  unguarded_literal_closure, unguarded_derived_literal_receiver and four
  unguarded captured/forwarded/reversed receiver tests. Ten reproduce in wtbase;
  the other two corpus-dependent tests are not registered in that worktree and
  are documented pre-existing failures. Serial source-regression **65/65**. An earlier run overlapped a rebuild and hit 10 stale producer-hash
  checks; that run was discarded. The final stable build was rerun without
  rebuilding, and all 65 checks passed.
- Unit tests: copies/block splits, original throw destination mutations,
  foreign effects, guard/success/receiver/ownership mutations; 200/201/400/800
  exact byte/work and one-less refusals. New pure-guard 800 cost:
  **26,830,042 bytes / 13,799,480 work** (whole planner including verifier).
  `phorphan` now completes with the existing Node/mutation oracle, rather than
  weakening a refusal assertion. The new O0 fixture gives **26 Node scenario
  comparisons / 8 observed mutations**, syntax checks, plus **2 explicitly
  refused default-optimizer handler layouts** (CatchRegionError::kHandlerShape).
- grouping_bytecode.py was run at default and O0. Strict adapted full-record
  comparison: **0 exact / 2 differ / 0 unverified**; all methods compile. The
  changed expression method `run` is instruction/handler-identical in both
  modes. `pure` differs only in the Hole diagnostic name; entry adds a guard
  on its already-initialized recovered `pure` binding (plus default register
  transports). Literal/string byte offsets/emission order also change, with
  identical resolved literal/module identities. No normalization or false
  token-equivalence claim: the grouping token check rejects renamed/reordered
  declarations, as expected. Details and compiler hashes are in the fixture
  README. Scratch: `build/review/guarded-late/`. No commit/push/stash.


## Native member-update Reference consumed (2026-10-21)

- Baseline/wtbase **78278c38**. **o36/36985 m37638 originalPC378/working352
  completes under both contracts**. Get130 and Set134 consume the same retained
  load127 value through a verified member Reference. Native prefix/postfix and
  compound forms retain independent Get/ToNumeric/RHS/arithmetic/Set/result
  ports; no copied capture, extra member lookup or fabricated ExprId. The source
  target and operator are freshly checked in TreeFlow and on recovery projections.
- Only unmet member-call References seed this projection. Successful old plans,
  symbol updates, ordinary statement forms, literal exclusions and logical
  assignment admission stay unchanged. Strict store semantics are rechecked;
  no new premise. Original operand-role validation remains mandatory inside
  the certified intrinsic event set. Shared use/owner/effect indexes are prepaid,
  iterative, **O((V+E) log V)**; 200/201/400/800 exact byte/work boundaries and
  one-less refusals pass (800: **9,136,327 bytes / 1,759,389 work** for verification).
- Cohorts: **540 -> 541/620** previous flags, **596 -> 597/620** source;
  **0 regressions and 0 previously-complete text drift**. Only o36/36985's
  manifest row changes. Both new records pass node --check. Latest conservative
  four-child+parent RSS bounds: **166,363,136 bytes** source,
  **160,284,672 bytes** previous (below 1,000,000,000).
- Full build; serial source-regression **65/65**; targeted update/property/call
  tests **8/8**. Requested sweep **180/185**: only the documented pre-existing
  family_source_cli, tree_structure, try_tree, class_tree_source and
  try_tree_source failures. No assertions weakened. An initial overlapped-build
  archive-link failure was discarded; the complete build and suites were rerun
  without overlapping build commands.
- New es2abc default/O0 fixtures publish thirteen ordinary functions per mode
  plus two O0 catch factories. **5,852 Node differential cases**, **8 observed
  mutants**; the actual o36 callback separately matches its paired evaluation
  source on **140 async value/exception/effect/microtask cases**. Mutants cover
  target/result/role/order/consumption/ports/catch correspondence; copies,
  register permutations, block splits and exact resource exhaustion pass.
- The optimized catch fixture keeps **kRegion > kLayout > kHandlerShape**,
  independently reproduced on 78278c38. Catch-region admission is not widened.
  Recompile comparisons use the unmodified grouping_bytecode.py: **8 exact /
  48 differences / 0 unverified** across 28 wrappers and two compiler modes;
  all 28 Node syntax checks pass. Captured-let initialization/guards, extra O0
  copies and unchanged old scratch lowerings explain the inspected differences;
  these are not counted as bytecode-equality or grouping-token passes.
- Baseline census: **9 scratch update sites in 7 complete source records**;
  **8 in 6 previous-contract records**. Another 249/248 direct binary-store
  spellings are potential, unproved native candidates. Combined syntax census
  touches 26/24 records; all remain unchanged.
- Design/runtime citations, target source comparison and detailed bytecode
  categories: [member-update-constructor-events.md](member-update-constructor-events.md#native-retained-member-references-2026-10-21-baseline-78278c38).
  Evidence: `build/review/member-native/` (`build-final`, `regression`,
  `sweep-accepted`, `unit-result`, `cohort-*-diff`, `target-differential`,
  `roundtrip-accepted` and `census-*`). No commit, push or stash; unrelated
  sample.tar.gz preserved.


## Constructor-arm events; member update remains open (2026-10-20)

- Baseline/wtbase **2e33dc77**. **o7/28433 m28692 now completes under both
  contracts**. The new constructor event view joins the existing private literal
  forests to the constructor invocation/result and independently reconstructs
  original inputs, unique observations, commits and exception/handler identities.
  It is consumed only when old conditional coverage fails for an unmet member
  Reference. Existing schedule, TreeFlow and recovery checks remain mandatory;
  no printer change, allocation-exclusion change or new premise.
- **Partial delivery:** o36/36985 m37638 originalPC378/working352 remains at
  `kNotInline > kRoot > kCrossRegionValue`. Its base load127 is shared by
  Get130/Set134. Native member updates require a joint retained Reference and
  Get/conversion/RHS/Set/result ports, not an inline exemption. The current
  symbol-only UpdateExpr and single-property-action recovery path are unchanged.
  Exact IR, runtime citations and remaining integration:
  [member-update-constructor-events.md](member-update-constructor-events.md).
- Cohorts: previous flags **539 -> 540/620**, source **595 -> 596/620**;
  **0 regressions; 0 previously-complete text drift**. Only o7/28433's manifest
  row changes in each. Both newly emitted records pass node --check. RSS repeats
  have identical manifests; conservative four-child+parent upper bounds are
  **165,036,032 / 172,998,656 bytes**.
- Full build; **65/65** serial source-regression; **13/13** final targeted.
  Requested sweep **260/273**. All 13 failures reproduce with freshly built
  2e33dc77 baseline targets: family_source_cli, tree_structure, try_tree,
  literal_construct, mixed_literal, phased_literal, class_tree_source,
  literal_closure_source(+unguarded), derived_literal_receiver_source(+unguarded),
  phased_arm_selection_source and try_tree_source. No assertions weakened.
- New real es2abc default/O0 fixtures: seven methods publish per input;
  **4,688** positive Node scenarios and **10** observed mutations. Three
  constructor methods have **12/12 exact** default/O0 recompile comparisons,
  with no register/branch/handler/metadata normalization. The unchanged ordinary
  update lowerings have **6 matches / 10 differences**, explicitly reported;
  they are not counted as native member-update support. Grouping-only token
  checks flag original/recovered parameter names and are not passes.
- View/verifier mutations cover arm/owner, inputs, role, consumer, order, missing
  or duplicated events, Commit and exception/handler changes; early escape
  retains refusal. Exact byte/work boundaries at **200/201/400/800**; one less
  refuses. Width800 costs **9,293,274 bytes / 1,143,257 work** for view+verifier.
- Evidence: `build/review/member-updates/` (cohorts/comparisons, manifest changes,
  RSS, full build, source-regression, targeted-final, sweep, baseline-failure
  results, fixture compiler commands and bytecode reports). No commit/push/stash;
  unrelated sample.tar.gz preserved.


## Shared-phi nullish call References (2026-10-20)

- Baseline/wtbase **f1eb2418**. **o39/12680 m13322 completes under both
  contracts**. The new view proves the complete same-phi null/undefined
  selection by four-domain partitions, retaining every original child/test/
  phi edge. Joint-use and eager-ancestry verification compose the two saved
  member callees without a second lookup. TreeFlow/OriginalFlow/recovery
  independently rederive the view and original event correspondence. No new
  premise, printer change, phased admission, or allocation exclusion change.
- Both 40-input cohorts finish: previous flags **538 -> 539/620**, source
  **594 -> 595/620**. **0 regressions; 0 previously-complete text drift**.
  The only changed manifest row in each is **o39/12680**. Both newly emitted
  records pass `node --check`. Conservative 4-child RSS upper bounds plus
  parent are **165,658,624 bytes** / **175,620,096 bytes**, below 1 GB.
- **o36/36985 m37638 PC378** still requires a member-update Reference
  certificate for the shared captured base (Get + Set + numeric result).
  **o7/28433 m28692 PC166** still requires the constructor-result wrapper
  around verified literal forests. Existing typed refusals are unchanged;
  **o5/28303** was not pursued. Exact IR and the next proof boundaries:
  [cross-region-call-values.md](cross-region-call-values.md).
- Extended joint-selection unit cases cover direct/nested references, copies,
  register/block variants, proof/edge/domain/fallback/effect/operand mutations,
  and **200/201/400/800 exact work+byte boundaries**. At 800 nested calls the
  exact allowance is **90,682,592 bytes / 21,949,101 work**; at width800 it is
  **35,744,950 / 8,257,111**. One less refuses with the typed limit.
- Real SDK fixtures: **5 O0 methods publish**, **5 optimized-input encodings
  retain their typed Reference refusal**. New Node differential: **17,280
  scenarios**, all **10 mutations observed**; existing Boolean differential:
  **21,000 scenarios**. All **10/10** default/O0 per-method disassemblies match
  exactly, no instruction/control/handler/register normalization. The separate
  grouping-only token checker correctly flags parameter renaming (5/5); it is
  not counted as a grouping pass. Compiler identity/commands are pinned in the
  fixture manifests and raw comparison report.
- Full build passed; **65/65 serial source-regression**, **7/7 targeted
  tests**. Requested sweep **208/214**; the six failures are pre-existing:
  `family_source_cli_test`, `tree_structure_test`, `try_tree_test`,
  `class_tree_source_test`, `try_tree_source_test`,
  `phased_arm_selection_source_test`. All six were additionally reproduced by
  the exact same commands against freshly linked **f1eb2418** baseline
  binaries (`baseline-failures.json` and individual baseline logs). Only the
  three optional/nullish fixture expectations moved refusal -> publication,
  backed by the new differential; no negative expectation was weakened.
- Scratch: `build/review/remaining-calls/` (final cohorts `verified-source` /
  `verified-previous`, RSS-measured identical manifests in `final-source` /
  `final-previous`, `manifest-changes.json`, `unit-final.log`, `bytecode/`,
  `full-build-final.log`, `source-regression-final.log`, `targeted-final.log`,
  `sweep-final.log`).
  No commit/push/stash performed; unrelated `sample.tar.gz` preserved.


## Native switch fall-through (2026-10-20)

- Baseline/wtbase **f5c62475**. **o18/57687 completes under --language-source**;
  m58255's effectful close case is owned once, entered by original fall-through
  edges e31/e33. Native `SwitchStmt`/case syntax, fresh value/edge-derived control
  verification, TreeFlow and every recovery projection preserve the cached
  discriminant, lazy case tests, default position, breaks, returns and loop
  continue. Empty labels have required retention. No new premise; old successful
  if-ladder plans are unchanged. Details and exact original/emitted callback:
  [native-switch.md](native-switch.md).
- Both 40-input cohorts: **538/620 unchanged** (previous flags),
  **593/620 -> 594/620** (source); **0 regressions, 0 complete-source text drift**.
  Only source-contract record o18/57687 changes its manifest. Its previous-flag
  capture refusal in m57863 PC123 is unchanged.
- Full build passed; **65/65 source-regression**, **3/3 new tests**;
  requested sweep **186/192**, six known failures independently reproduced with
  rebuilt wtbase targets. Real es2abc fixture: **3,150 Node scenarios per flag
  set**, plus **260 paired target scenarios**, mutations and 200/201/400/800
  width/depth exact budgets. New output passes `node --check`.
- Per-method es2abc round-trip: all seven pairs compile at default/O0;
  strict assembly equality is **4/7 default, 0/7 O0**. Remaining Boolean lowering,
  private storage/register transport and jump-to-follow differences are listed
  individually in the design note; no broad normalization or equality claim.
- Scratch evidence: `build/review/native-switch/`; conservative four-child plus
  parent peak RSS upper bounds are below 174MB. Unrestricted test-only census:
  41/51 previously complete records (68/89 sites, previous/source) would pass
  native publication; production does not convert them. Phased/nested unproved
  ownership, shared lexical scope and effectful loop-continuation corridors
  keep typed refusals. No commit, push or stash performed.

## Switch ownership checkpoint: shared optional-break corridor (2026-10-20)

- Baseline **ca4fc005** (HEAD and built wtbase). This is a **partial round**:
  **o19/18254 completes under --language-source**; effectful native switch
  fall-through in o18/57687 remains unimplemented, and o32/40109 m40670 retains
  `DecisionPrefixError::kPrefixArms` at op183 PC476. The source tree currently
  lacks `SwitchStmt` and case/fall-through recovery ports; no effectful body is
  duplicated or ignored. See [switch-case-ownership.md](switch-case-ownership.md)
  for the original-edge diagnosis and remaining integration boundary.
- `ControlForward` records an original incoming edge into a verified epsilon
  corridor: no live input/result/phi transfer/effect/exception and unchanged
  natural-loop activation. An independent fresh derivation checks the view,
  then the unchanged region verifier proves all original edges and unique
  ownership. Memoized corridor closure handles block splits in linear work.
  The normal plan exports only real EdgeIds. TreeFlow records epsilon ports
  without invented expressions/statements; original and recovery flows keep
  the original graph. Successful old plans take precisely their old path.
- Cohorts vs wtbase: previous flags **538/620 unchanged**, source contract
  **592→593/620**, zero regressions and zero prior-complete text drift. Only
  o19/18254's manifest failure/status changes; previous flags retain its existing
  m19967 capture-scope refusal. The whole newly published record passes Node
  syntax. Repeat final cohort runs and OS RSS are under
  `build/review/switch-ca4fc005/`.
- New fixture: counted loop + multiple switch cases + optional calls, **800
  independent Node observations per flag set**, four observed mutants. Actual
  o19 callback: **960 original/emitted scenarios**, including changing reason
  and enum-property getters, callback/log effects, devices and pause failures.
  Paired source is never engine input. Mutation/unit tests retain the refusal
  for effectful shared bodies, definitions, throwing operations and phi
  transfers; owner/port/target forgeries reject. Exact 200/201/400/800 byte/work
  limits, original-ID permutation and split corridors pass.
- Full build and focused final tests **5/5** pass. Fixed source regression
  **65/65** passes; requested sweep **194/200**. Its six failures are unchanged:
  `family_source_cli_test`, `tree_structure_test`, `try_tree_test`,
  `class_tree_source_test`, `try_tree_source_test`,
  `file_generator_return_loop_source_test`. Four reproduce with wtbase CTest;
  the two not registered there reproduce with current scripts and wtbase
  executables. No assertion is weakened. The old empty-overlap unit graph now
  asserts verified epsilon ownership, with an effectful version retaining its
  original refusal (and an independent fixture differential).
- Final 800-unit exact admission: **9,466,343 bytes / 3,750,042 work units**;
  minimum-minus-one refuses. Both final cohort runs report all 40 exporters
  successful. Conservative four-child-plus-coordinator OS RSS is at most
  **169,738,240 bytes** (largest individual child 41,844,736), below 1 GB.
- SDK `grouping_bytecode.py` default/O0: module entry exact, both fixture
  functions differ by native-switch vs recovered-if layout, strict comparison
  orientation, feedback slots, O0 register/copy allocation, and the numeric
  counter's redundant conversion. **0 exact / 1 different record per mode**;
  this is not claimed as bytecode equality. No allowance/normalization was
  added. Node and independent original-edge flow supply the semantic evidence.
  Compiler identity/commands/hashes and full differences are documented.
- No commit, push or stash. The pre-existing untracked sample archive is untouched.


## Control ownership: shared abrupt tails (2026-10-20)

- Baseline **aa545dd4** (HEAD and wtbase). Fresh diagnosis of all four duplicate
  ownership records is in [control-shared-terminals.md](control-shared-terminals.md).
  `ControlOwnershipError(0)` is duplicate traversal, not duplicated bytecode.
- `control_plan.cc` retains every successful existing layout. On an incomplete
  ownership census, dominator/ReachMeet and real-postdominator facts can prove a
  shared single-completion abrupt suffix and refine follows once. The disputed
  continuation stays ordinary; decision prefixes still require all-path entry.
  No block/edge/effect is duplicated, no verifier is loosened, no new premise.
  Independent control verification, TreeFlow and recovery stay mandatory.
- **o38/13920 SendCommandComponent completes in both flag sets.** m14655's
  shared early returns no longer absorb the final continuation. o32/40109 m40670
  passes control and next refuses at `DecisionPrefixError::kPrefixArms`, op183
  PC476. o18/57687 (real switch fall-through) and o19/18254 (shared switch / optional
  normal join) retain their exact original refusal. Those are separate work.
- Both 40-input cohorts vs wtbase: **537→538/620** previous flags,
  **591→592/620** source contract, **0 regressions, 0 prior-complete text changes**.
  All new outputs pass Node syntax. No printer change. `tree_failure_cli_test`
  additionally asserts the new completion and CLI/manifest correspondence.
- Real es2abc fixture: three functions (including protected dispatch), **1,440
  Node scenarios per flag set**, five observed mutants. The real application's
  recovered callback is independently compared with its original source in
  **4,176 scenarios per flag set**, including changing getters, receiver identity,
  throws and early returns. Source never enters the engine. Unit tests cover
  normal/projected graphs, internal diamonds, linear splitting, ID permutation,
  ownership/entry/port mutations and exact 200/201/400/800 work+byte boundaries.
  At 800: 3,209 vertices, 731,872 work units, 2,025,543 prepaid bytes.
- Full build passed; fixed source-regression **65/65**; focused final tests **4/4**.
  Final requested sweep **156/162**. Six baseline failures remain:
  `family_source_cli_test`, `tree_structure_test`, `try_tree_test`,
  `class_tree_source_test`, `try_tree_source_test`,
  `file_generator_return_loop_source_test`. Four were reproduced by wtbase CTest;
  the two not registered in that build were reproduced with the same current
  scripts and wtbase executables. No expectations were weakened.
- SDK default/O0 recompile comparisons: `classify` and module entry are exact;
  dispatch and protected dispatch differ by source if-ladder inversion/layout
  and consequent registers, labels, feedback slots and addresses. Strict
  `grouping_bytecode.py` therefore reports **1 differing record per mode**, not a
  bytecode-identity pass. No normalization/allowance was added. The full diff,
  unchanged handler coverage and semantic validation boundary are documented.
  Repeat full-cohort OS RSS measurements bound four concurrent child peaks plus
  the coordinator at **164,216,832 bytes** (largest child 40,321,024), below 1 GB.
  Evidence is under `build/review/control-ownership/`; nothing committed/pushed.


## Readable output: await/class/optional envelopes and negated equality (2026-10-20)

- HEAD **3b93b16c**, OLD/wtbase **92e4bfcb** as authorized. Both 40-input
  cohorts retain their complete sets: **537/620** previous flags,
  **591/620** source contract; all 1,240 statuses and first causes are unchanged.
- [readable-grouping.md](readable-grouping.md): real print contexts now decide
  await, certified named-class and optional/nullish projection grouping.
  Required assignment/member, await/member, postfix chain termination, unknown
  contexts, indirect-call wrappers and braces are preserved. Under ReadableV1,
  proven initializer replacements carry NOT only to `!=`/`!==`, emitting their
  exact equality complement; relational operators are excluded. Shared index
  work is linear, prepaid and covered at 200/201/400/800 exact byte/work limits.
- Source contract: **115 changed emitted files** (114 complete +1 partial),
  **413** removed pairs, **16** equality rewrites. Previous flags: **98** files
  (95 complete +3 partial), **299** pairs, **12** rewrites. Acorn/token and Node
  syntax checks pass every changed file. One ArkTS file uses a type-only Node
  shadow with annotations checked identical; the compiler receives real types.
- SDK default and O0 each: source **108 exact +7 witnessed /0 differ/0 unverified**;
  previous **94 exact +4 witnessed /0 differ/0 unverified**. Strict is the
  default. The new opt-in `--negated-equality` acceptance recompiles OLD with
  only the independently AST-proven operator rewrites and requires NEW to match
  that entire disassembly exactly. No register/branch/handler normalization.
- Grammar census: source await-assignment grouping **70->0**, statement-await
  **268->0**, class envelopes **2->0**, optional `+` envelopes **20->0**,
  negated inequalities **16->0**. Raw `= (await` **72->2**: the two survivors
  are required member bases. All 6 required await/member and 164 assignment/member
  groups remain. Detailed previous-flags counts and examples are in the design.
- Full build passed; final fixed suite **65/65**; focused checks **18/18**;
  bytecode-tool unit checks **3/3**; receiver-spelling refresh **4/4**.
  Broad sweep: **483 selected**, raw **450 pass/33 fail**. After the explicit
  spelling and isolated timing reruns: **456 pass/27 baseline-reproduced failures**. All
  application graph shards pass; no new semantic failure remains.
  The concurrent exploratory run's fixture ENOENT is superseded by the clean
  fixed rerun. Definition-elision's loaded VM-timeout mismatch passes its
  isolated fixture+Node rerun **2/2**. The community-ability graph also passes its final isolated full matrix
  (**104 cases/330 faults/66 swaps/22 mutations/2 equivalents**), after two
  worker-timeout attempts retained in the logs. Paired OLD/NEW checks add
  **80/80 unchanged complete records**, 7 changed files and 30 removed pairs;
  token/Node **8/8**, SDK default/O0 **7 exact/0 differ/0 unverified** each.
  No timeout, case inventory, mutation or oracle was weakened.
- Existing stale spelling checks were updated for await/generator/backup,
  capture scope, precedence/Boolean contexts, conditional snapshots, VoIP,
  card-item, navigation and reversed receivers. Every mutation still changes
  valid source and is behaviorally detected. Snapshot-position failure also
  reproduces on wtbase at `snapshot_syntax_test.cc:109`.
- Evidence: `build/review/readable2-3b93/` (fresh cohorts, changed-file SDK/token
  reports, grammar census, exact commands/hashes, build/CTest logs). Fresh 80-job,
  four-worker resource run: max engine RSS **44,023,808 bytes**, conservative
  engine+runner bound **197,705,728 bytes**. No commit/push/stash; unrelated
  `sample.tar.gz` is untouched.

## Remaining o32 closes: nested entry boundary — partial (2026-10-20)

- Baseline/wtbase **92e4bfcb**. This round is **not complete**: no new method or
  record publishes. Source cohort **591/620**, previous flags **537/620**;
  both40-input comparisons have zero regressions, zero complete-text changes,
  and **zero manifest changes**. The three first refusals remain
  `PhasedMethodError::kControl > ExceptionControlError::kMultipleExits`:
  m42717@633, m47128@398, m23306@149 (working125).
- [for-of-remaining-close.md](for-of-remaining-close.md): derive an original
  enclosing-close entry boundary, rather than walking through its effectful
  implementation. m42717 now derives all four close copies and verifies their
  separate priorities. Inner exit **Commit685 -> Before687** and outer entry
  carry the same **Return(V232, caller)**. Fresh backward guard verification
  rechecks this correspondence. Structurally unreachable handler rethrows are
  excluded from arrivals using original exception dominance, not a PC rule.
- No nested ownership admission was added. Remaining m42717 witnesses:
  inner private-state live-out **PC753**, outer return/inner-wrapper role
  **Try4**, inner-body dispatch **PC705**, outer-body dispatch **PC480**.
  Shared completion storage and CURRENT inner-error -> outer-Throw dispatch
  still need joint ownership. m47128's second close remains body-dispatch
  **PC717**, plus unimplemented captured per-iteration binding; m23306 remains
  raw async correspondence **original99/working96**. These are kept typed.
- Added real es2abc O0/default fixture with compiler/command/hash registry,
  original-edge/correlated-value mutations, omitted-close rejection,
  200/201/400/800 padding, register renumbering, and exact bytes/work limits.
  O0 entry/priority checks pass; default fixture has the earlier ExceptionPlan
  layout gap@450. Neither is counted as engine-output Node/round-trip success.
- Full build passed; fixed regression **65/65**; focused **4/4**;
  requested sweep **236/244**. The seven user-listed failures remain;
  `async_semantics_test` also reproduces the same bad_variant_access on a
  freshly built **92e4bfcb** wtbase target (previously documented below).
  Existing published for-of Node differentials and SDK comparison tests pass.
  No assertion was weakened into a claimed publication.
- Evidence: `build/review/for-of-remaining/` (cohorts, comparisons, probes,
  exact budgets, build/CTest logs, baseline-async reproduction, summary.json).
  Fresh80-job/four-worker resource run: max engine RSS **40,337,408 bytes**;
  conservative concurrent engine+runner bound **182,992,896 bytes**.
  No commit/push/stash performed; unrelated sample.tar.gz preserved.

## For-of close under an enclosing user try (2026-10-20)

- Baseline/wtbase **3e475a3b**. **o37/20175 m20512** and **o38/25106 m25655**
  now complete; their inner `kMultipleExits` refusals are gone. Source contract
  cohort **589→591/620**; previous flags **537/620 unchanged**. Both40-input
  comparisons have zero regressions and zero text changes to previously complete
  records; only the two source-contract RpcTool manifests change. No new premise.
- [for-of-user-try.md](for-of-user-try.md): separate verified ordinary enclosure
  identities from owned close members. Build a sealed close statement first,
  then install ordinary try/catch wrappers with the shared scope/corridor and
  try/loop composer. Completion ports are region/arm/target keyed; every original
  incoming edge remains. No fabricated graph, ExceptionPlan or ExprId. Independent
  control, TreeFlow and recovery checks rebuild ownership, scopes, catch targets,
  payloads, unique binding commits and exception routes.
- Transparent getter rethrows can terminate at the retained user catch after
  independent same-payload route verification. Guarded-read action regions and
  conditional TDZ exclusions keep their original dependencies and catch context.
  Private state, unverified activation/enclosure, ownership, scope, catch-state
  and incomplete nested/finalizer/async obligations still refuse. Buffers are
  admitted first; sparse port propagation bounds admitted N log N work.
- Real SDK fixtures have source/ABC/command/hash registries at default/O0.
  Engine-output Node: **865** main/member/multiple-close/catch traces; real
  RpcTool queries **648** paired-source evaluation cases; refreshed throw-domain
  fixtures add **36** cases, captured-local cells/skip add **108** plus effective
  mutations and call isolation. Paired source never enters the engine. Published
  full records pass `node --check`; full methods next to originals are retained
  in `build/review/for-of-enclosing/query-o{37,38}/comparison.md`.
- SDK comparisons use grouping_bytecode.py's strict assembly reader, with all
  register/branch/handler/metadata diffs preserved. The synchronous fixtures have
  **8 method comparisons:4 identical entries,4 differing scan bodies**; both O0
  recompilations verify the full protocol/evaluation proof. Default recompiles
  retain the existing handler-shape/layout gaps (331/129). All four real-query
  default/O0 recompilations succeed but differ from original bytecode; control
  restructuring, key binding, materialized reads, registers/IC slots and dead
  Throw-result checks are documented. Scsi's eight named calls are reproduced
  with matching API24/callable-name options; no error-message erasure is assumed.
  Compilation and Node are not claimed as Ark execution or bytecode equality.
- Full build passed; serial source-regression **65/65**; focused new/refreshed
  tests **21/21**, including mutations, register/block variants,
  200/201/400/800 and exact byte/work budgets. Sweep **219/226**: only supplied
  pre-existing family_source_cli, tree_structure, try_tree, class_tree_source,
  try_tree_source and the two file_generator_return source failures remain.
  Maximum measured engine RSS **42,713,088 bytes**; four-worker runner/child
  aggregate upper bound **189,759,488 bytes**. Logs and full diffs:
  `build/review/for-of-enclosing/acceptance-*`, `accepted-*-comparison.txt`,
  `resource-parallel/report.json`, `sdk-*` and `query-o*`.
- Async raw resume/rejection and finally completion derivation stay typed
  refusals. Re-probed DataDriver m42717 still needs CURRENT inner→outer completion
  propagation at692; it was not widened by this enclosure composition.

## Multiple for-of abrupt-close copies (2026-10-20, partial delivery)

- Baseline **1ea8d4e6**, also the independently built wtbase. Diagnosis and
  pinned spec/frontend references: [for-of-multiple-exits.md](for-of-multiple-exits.md).
  `kMultipleExits` is **4**; o15/37098 is unrelated `kCrossEntry` **3** and
  has no synchronous iterator acquisition in 273 decoded instructions.
- Compose complete guard/reference/outcome/priority close forests before the
  body-wrapper split. Shared protocol/original-edge/member indexes keep abrupt
  close copies separate from ordinary body operations. Follow private state
  only through certified copies; ordinary observations, user tries and missing
  exits still refuse. The independent verifier rederives all sets and the
  original exhaustion/canonical-boundary identities. Topology keeps the empty
  exhaustion corridor for native break, so register/block splits preserve one
  lexical loop exit. Every buffer is charged; sparse work remains bounded by
  the existing input-sized N log N grant. No new premise (V2 acquisition and
  the approved V4 external-exception-no-Hole predicate remain required).
- Extend the common evaluation, exceptional phi staging, operand/TreeFlow and
  recovery handoffs. Protocol catch/Hole/guard/phi state gets no source symbol.
  The new catch projection is derived from the verified inline-close split;
  old successful plans retain their original staging/root view. No generic
  internal-value, ownership, catch-state, scope or source check is relaxed.
- Real es2abc `multi` fixture moves from **kMultipleExits -> complete native
  for-of**. It exercises break/Return/Throw/same-loop continue; engine-output
  Node differential **270/270 traces**, including missing/null/primitive return,
  getter/call failures, original Throw identity/priority, receiver and zero
  iterations. Six fixtures have O0/default ABCs with hashes and compiler
  identity/options. Labelled/async/nested/user-catch/live-out forms remain
  explicit negative gates, not source-semantic passes. Unit tests include
  recovery/port/staging/split mutations, 200/201/400/800 graph padding,
  register/block-split equivalents and exact byte/work boundaries.
- SDK comparison uses grouping_bytecode.py's strict reader, no register/branch/
  handler normalization: **4 compiler runs / 2 pairs / 4 methods compared**;
  the module entry is identical in both modes (**2/4 methods**). The scan method
  differs by continue predicate inversion/redundant jump; O0 also exposes the
  recovered assignment binding's outside-loop initialization and temporary
  allocation. Both retain matching real acquisition, return-read, object-check
  and receiver-call counts. Recompiled O0 verifies the full standalone
  protocol; default remains **ExceptionPlanError::kLayout > CatchRegionError
  at PC112**. This is a reported round-trip analysis gap, not an equality/seal
  pass. Full diffs and exact options are retained in the SDK report.
- **No corpus target completes.** RpcTool m20512/m25655 now pass entries/ports/
  private state; their remaining ownership failure is the effectful outer
  ordinary try (Try4 PC236/H759 and PC246/H801). configService m47128 still
  needs cleanup forwarding at717 plus captured per-iteration binding and
  independent multi-acquisition composition. DataDriver m42717 still needs
  inner CURRENT-completion -> outer input at692. Async m23306 still needs the
  raw await/rejection adapter at original99/working96. All five retain their
  original first kMultipleExits refusals, including the RpcTool omissions.
- Full build passed; serial source-regression **65/65**; new tests **6/6**;
  focused close/body/ownership tests **5/5** plus those new tests (**11/11** together). Requested
  sweep **192/198**: supplied pre-existing family_source_cli, tree_structure,
  try_tree, class_tree_source and try_tree_source; additionally
  file_generator_return_loop_source fails at loop_closure_file_test.cc:1311
  identically on a freshly built **1ea8d4e6** wtbase. No new failure remains.
  Three former component-gap assertions now require the complete independent
  earlier proof and the exact later gate; source rejection and all existing
  behavioral/mutation assertions remain checked. tree_failure.mjs is unchanged.
- Both 40-input cohorts: **537/620 previous, 589/620 source**, **0 regressions,
  0 new completions, 0 text changes**. All manifests and all emitted source,
  including partial source, are byte-identical to baseline. Resource rerun
  max engine RSS **41,910,272 bytes**; conservative four-worker + runner bound
  **186,400,768 bytes**, below 1GB. Evidence under `build/review/for-of-multiple/`:
  acceptance build, source-regression/new-tests/sweep-verified logs, old/verified
  cohorts and comparisons, per-method verified probes, resource/report.json,
  sdk-verified/report.json and strict per-method diffs. No commit/push/stash.

## RpcTool query: edge-qualified explicit-throw domains (2026-10-20)

- Baseline **2186fbff** (wtbase verified at that commit). Diagnose both original
  query ABCs; the failing value is the iterator-close **Hole/error sentinel
  phi**, incorrectly propagated through a conditional explicit throw into the
  user's catch parameter. It is not an await/capture lifetime or missing
  source-binding problem. Exact SSA/PC traces, pinned equality semantics and
  the proof are in [exception-throw-domain.md](exception-throw-domain.md).
- Add a shared prepaid original exception-CFG edge-dominance/SCC and scalar-copy
  index. Derive and independently rederive a non-Hole constraint only for an
  explicit throw dominated by an unequal-to-Hole edge of the same dynamic SSA
  identity. Filter that dispatch contribution, never the global SSA value or
  another catch source. Keep local raw Hole throws, other internal kinds,
  comparator exceptions, TDZ guards and original effect/Commit order. Cyclic
  definitions keep the conservative refusal. Complexity O((N+E+V+U) log(N+V));
  all buffers admitted before allocation. No new source/runtime premise.
- Only failed ordinary input proofs invoke the fallback. Preserve an existing
  omitted-member gap's provenance when it progresses to located kMultipleExits;
  this does not admit unrelated omissions or supply executable unknown bodies.
  Both RpcTool classes remain **partial status4**, with their recovered methods
  unchanged. Query remains omitted: **m20512 TryId0 PC640/H665** and **m25655
  TryId0 PC682/H707**, now **PhasedMethodError::kControl >
  ExceptionControlError::kMultipleExits**. No native-for-of ownership loosening.
  o36/11209 is not attempted because neither target completes.
- Full build passed; serial source-regression **65/65**; focused new/omission
  tests **4/4**. Width/depth 200/201/400/800 pass exact discovery/verifier
  byte/work boundaries and mutations (payload/edge/branch/evidence, alternate
  entry, dropped/inverted guard, raw Hole, other internals, stale activation).
  At width800 discovery uses **4,758,692 bytes / 1,756,691 work**.
- Pinned es2abc O0/default fixtures: Node compares **2 engine-output traces /
  10 behavior scenarios**, detects **6 mutations**, and checks **2 partial
  class good() methods** while asserting query is absent. Twelve distinct
  contract/fixture/optimization cases retain exact typed refusals, not passes.
  The raw close fixture verifies the new domain facts in the unit test. Both
  strict SDK recompilations of the published handler fixture match the source:
  **2/2 complete assemblies, 4/4 methods identical**, including handlers/module
  metadata, with no normalization. SHA/commands and the identical AST export
  alias adaptation are recorded by the reusable round-trip tool.
- Both measured 40-input cohorts remain **537/620 previous**, **589/620 source**,
  with **0 regressions, 0 new completions, 0 text changes** in complete records.
  Only o37/20175 and o38/25106 manifests/omission-location comments change in
  either contract; partial class bodies are otherwise byte-identical. CLI /
  manifest evidence and text parity **4/4**, target partial `node --check`
  **4/4**. Max measured engine RSS **45,006,848 bytes**; conservative four-worker
  engine bound **180,027,392**, plus runner peak **20,103,168**, below 1GB.
- Requested sweep **178/192**, with exactly the supplied **14 pre-existing**
  failures: family_source_cli, tree_structure, try_tree, derived_cells,
  class_tree_source, derived_cells_source, unguarded_derived_cells_source,
  try_tree_source and the six captured_receiver variants. No new failure and
  no assertion weakened. Source/SDK fixture metadata and both JSON paths are
  checked by the new tests; no corpus source was supplied to the engine.
  Evidence under `build/review/rpctool/`: full build, serial65/new-tests/sweep
  logs, raw SSA probes, immutable OLD/verified cohort outputs, resource reports,
  manifest-change census and SDK full diffs. No commit, push or stash.

## Exception-aware captured-cell scope (2026-10-20)

- Baseline **adec8da6**, including the independently built wtbase engine.
  Diagnose all four ScopeError::kInitialization records from original ABC.
  The largest common group is **o37/20175 + o38/25106**: an async callback
  captures the pending result of `let data = await bindDeviceDriver(...)`
  before its first store. o26 is a late Language **write** requirement;
  o36 is an already initialized receiver cell after an unrelated loop. Those
  two distinct proofs are unchanged. Exact PCs, slots, environment/capture
  chains and independent source lines are in [capture-scope.md](capture-scope.md).
- Add a prepaid original exception-CFG unique-store/allocation-Commit index,
  freshly rederived by the verifier once per phased owner. Working dominance
  independently requires the real Commit and retains exceptional paths.
  A native deferred declaration uses the store's private descendant scope only
  when it contains every access/demand and introduces no additional loop entry
  relative to the original environment activation. Builder and TreeFlow both
  reconstruct this scope; common name, capture, exception and recovery proofs
  still run. No synthesized initialized capture, unguarded Language exemption,
  new source premise, printer change or plan-local cross-owner CellId join.
- Both RpcTool **bind methods now recover** and preserve the callback's native
  TDZ before success and after rejection. Neither whole record completes:
  o37 now has an omitted **query m20512 PC804**, and o38 **query m25655 PC846**, both
  **ExceptionInputError::kInternalValue**. Do not chase those distinct member
  obligations in this slice. Only these two manifests change under either
  flag set: refusal status3 becomes partial-class status4, with method/entry
  spans and the exact omitted-member causes. CLI/manifest parity **8/8**.
- Full build passed. Serial source-regression **65/65**; targeted tests **8/8**
  including all three new unit/CLI/SDK tests. Mutations cover wrong slot,
  environment/allocation, store, certificate interval, capture family/scope,
  reset, catch route, an old allocation crossing a loop and native TDZ/reader
  behavior. Width and split/copy scale 200/201/400/800 pass exact byte/work
  boundaries for original discovery, capture plans, working deferral and native
  scope proof. At800 the native scope admission boundary is **716,914 bytes /
  342,575 work**, or **2,131,314 / 1,048,195** with added copy blocks.
- Real pinned es2abc fixtures: three O0 source-contract outputs and two O0
  previous-contract outputs publish. Node compares **5 full traces / 25 call
  scenarios** plus retained readers, with **13 detected behavioral mutations**;
  `node --check` also passes the two new partial record outputs under both
  contracts. Seven fixture/contract cases assert precise remaining refusals
  (default-optimized catch-store/catch-region limitations, and the previous
  contract's async callback array-return EvaluationError::kOwnership).
- SDK round trip: **6/6** emitted compilations succeed at O0/default;
  **18 methods compared**, with **6 identical entry methods / 12 differing
  function-callback methods**, and no register/branch/handler normalization.
  The differences are parameter-to-private-cell body initialization, redundant
  proven-nonthrowing guards, alpha-renamed guard strings, and equivalent
  inverted branch layout/cache operands. They are retained and explained in
  the design note, not counted as bytecode equality. Existing Acorn AST export
  alias adaptation is applied to both sides; compiler SHA-256 and commands are
  recorded. No Ark runtime execution is claimed.
- Both complete 40-input cohorts have **zero regressions / zero text drift**:
  previous flags **537/620**, source contract **589/620**, unchanged complete
  sets. Largest final child RSS **41,762,816 bytes**; the four-worker bound is
  **167,051,264 bytes**. Evidence, all changed manifest fields, recovered bind
  methods, raw instructions, source comparisons and exact budgets are under
  `build/review/capture-scope/`.
- Required broad sweep: **178/194**, with the **16 supplied pre-existing
  failures**: family_source_cli, tree_structure, try_tree, derived_cells,
  class_tree_source, derived_cells_source, literal_closure_source,
  unguarded_derived_cells_source, unguarded_literal_closure_source, the six
  captured-receiver variants, and try_tree_source. No existing expectation
  changes were necessary; tree_failure does not pin the two RpcTool records.
  No commit, push or stash was performed.

## Joint selection ownership for member-call arguments (2026-10-20)

- Baseline **1f4999b8** (wtbase binary verified at that commit). Add an
  unmet-reference-only `JointSelectionUse` certificate for an original phi's
  pure predicate occurrences and unchanged keep edge. Fresh truth equations,
  original edge identities and independent forward event intervals must all
  verify; no new source-language premise, opcode-sequence admission, printer
  change or blanket phi-use exemption. Shared prepaid indexes, explicit stacks
  and path compression preserve O((V+E) log V). The exact IR and remaining
  nullish obligation are in [cross-region-call-values.md](cross-region-call-values.md).
- **o18/22901 m24302 PC212** and **o18/38531 m39900 PC212** now complete.
  Their callback prints
  `Button.enabled(!!$local0.ca && !!$local0.cert && !!$local0.privateKey)`.
  Paired source line186 in each file independently agrees. Source was never an
  engine input. **o39/12680 m13322 PC415 remains refused**: its nullish root
  owns a partial child sharing phi20, so there is no complete retained-value
  truth-event projection. This requires shared-phi fallback/keep-edge
  correspondence, not a premise. o7 constructor arms were not attempted.
- Full build passed; source-regression **65/65** serial; new unit/Node tests
  **2/2**. Unit tests cover copied/renumbered/split variants, extra consumers,
  changed keeps/owners, missing/duplicated records, observable barriers and
  independent tree/recovery operand mutations. Many-call and one-call width
  scales 200/201/400/800 pass exact byte/work boundaries; at800 the admitted
  boundaries are 47,145,912 bytes / 11,878,221 work (calls) and
  18,869,302 bytes / 4,581,544 work (width).
- Node differential **21,000 scenarios**, preserving undefined/NaN/-0/object
  identity, function ABI, getter/throw order, receiver and saved-callee identity;
  receiver/operator mutations are observed. Three O0 fixtures publish; eleven
  other input/compiler cases assert their precise remaining reference refusal
  and are not counted as successful recovery. Recompiling the three published
  fixtures with the pinned es2abc at O0 and default gives **6/6 identical full
  disassemblies, 12/12 identical methods**, using grouping_bytecode.py helpers,
  without register/branch/handler/metadata normalization. New record outputs
  pass `node --check`.
- Both complete 40-input cohorts have **zero regressions and zero text drift**:
  previous flags **535 -> 537/620**, source contract **587 -> 589/620**. Only
  the two o18 records change status/diagnostics. HardKeyUtils remains complete
  and byte-identical. Largest child RSS is 43,204,608 bytes; the conservative
  four-worker bound is 172,818,432 bytes. Evidence is under
  `build/review/joint-selection/` (verified cohorts, comparison logs, exact
  budgets, SDK commands/hashes/disassembly, test logs).
- Required broad sweep: **248/268**, with 20 documented pre-existing failures.
  `phased_arm_selection_source_test` was independently reproduced on wtbase
  **1f4999b8** (`0 !== 2` at its existing assertion). The initial sweep also
  exposed one intentionally stale `selection_consumers_cli_test` expectation:
  its member fixture is exactly the newly supported Boolean conjunction. It
  now requires completion under both contracts, 22 additional differential
  scenarios and four detected receiver/operator mutations, preserving all
  earlier 42 differential executions and eight mutations. The final full
  sweep passes that test; `evaluation_failure_cli_test` likewise requires both
  new records complete and identical across manifest/CLI publication.
  No commit, push or stash was performed.

## Cross-region call values: joint normal selection intervals (2026-10-20)

- Baseline **041abdba**. Diagnosed all seven current member-reference refusals
  from original decoding, Value IR and fresh evaluation placements; exact
  IDs/regions, pool-resolved member names and remaining proof groups are in
  [cross-region-call-values.md](cross-region-call-values.md). These are saved
  member callees crossing argument-control regions, not one generic escaped
  argument-value problem. No new source-language premise is used.
- Add an unmet-reference-only fallback joining **already-verified normal
  selections** and their eager operand forests into one ordered interval.
  `LogicalReferenceRoute` preserves original phi/branch/use identities. Shared
  canonical-use indexes, path-compressed consumer roots, CSR membership and
  sole-entry corridor ranks avoid layout/OpId-order admission and repeated CFG
  walks. All buffers and retained certificate storage are prepaid. The reverse
  builder and independent forward verifier preserve single consumption,
  saved callee/receiver, conditional execution and caller-visible exceptions;
  existing CallPlan, TreeFlow, OriginalFlow and recovery checks remain required.
- **o21/16320 m17082 PC171 completes** (`onKelvinMonitor`): the two `mon.value()`
  calls stay distinct, each with its own retained snapshot, inside the original
  `hilog.info` argument. The other six targets' chains/PCs are unchanged. Joint
  predicate/keep-edge ownership (the o18 pair and the extra dependency in o39),
  constructor-wrapped literal arms, numeric-update result composition and the
  retained guarded-read case remain refused. No check was removed or retried.
- Fresh 40-input/module cohorts against built wtbase at **041abdba**:
  previous flags **534 -> 535 / 620**, V5 **586 -> 587 / 620**, **0 regressions,
  0 text changes** to previously complete records. Only o21/16320 changes its
  record manifest. All 40 engine runs exit 0 in each cohort; the export wrapper
  also counts non-module entries (1007 total), independently censused down to
  the 620 module records. Both new record outputs pass `node --check`.
- Full build passed. Final `source-regression -j 1`: **65/65**. New unit/real-ABC
  integration tests: **2/2**; existing logical/literal/snapshot foundations:
  **6/6**. Requested call/reference/optional/guard/temporary/tree/flow/recovery/
  CLI/receipt/manifest sweep: **181/195**, no newly introduced failures. Nine
  selected failures match the supplied known list. The five additional selected
  failures were reproduced after rebuilding baseline `derived_cells_test`:
  `unguarded_literal_closure_source_test`,
  `unguarded_derived_literal_receiver_source_test`,
  `unguarded_forwarded_receiver_source_test`,
  `unguarded_reversed_forwarded_receiver_source_test`, and
  `unguarded_reversed_initialization_forwarded_receiver_source_test`.
  Full names and baseline repros are retained in the scratch sweep logs;
  no failing test was weakened. `tree_failure.mjs` passes unchanged.
- Real DevEco O0/default ABC fixtures pass **3456 engine-output/original Node
  scenarios**, including throwing arms, getters/coercions, receiver/callee
  replacement, non-callable timing, ABI and optional nullish behavior. A wrong
  value-call mutation is observed; the retained joint-use negative fixture
  keeps `kNotInline`. Unit mutations cover route/call/consumer/arm identity,
  omitted/duplicated consumption and unowned effects. Register/copy/block-split
  variants pass. 200/201/400/800 width and call-count tests pass exact byte/work
  boundaries (800 calls: **68,695,690 admitted bytes / 20,153,586 work**;
  width800: **30,971,359 / 8,912,631**).
- SDK comparison uses `grouping_bytecode.py`'s unmodified strict assembly helper,
  pinned compiler SHA-256 `4d921b123d05...`. Default: **4/4 methods and whole
  metadata disassembly identical**. O0: **2/4 identical**, two optional methods
  have explained explicit private-snapshot initialization/stores and consequent
  temporary-register shifts; raw diffs are preserved, not normalized to passes.
  Source export-alias adaptation is documented and semantics-neutral.
- Scratch evidence: `build/review/cross-region-calls/` (`accepted-*`, `cmp-accepted-*`,
  `verification.json`, `new-tests-verified.log`, `sweep.log`, `baseline-extra-*`,
  `bytecode-verified/`). Final cohort largest child RSS **42,991,616 bytes**;
  four concurrent engine children conservatively bound at **171,966,464 bytes**.
  No commit, push or stash.

## Member class-inner bindings: o0/4660 published (2026-10-20)

- The real member-family pipeline now consumes the fresh sealed class-self
  occurrence/storage proof before child capture verification. Methods,
  accessors, static methods and nested/forwarding member closures get a typed
  `kClassInner` binding in a real class-inner scope. Original capture transport
  remains checked separately; source name/cell analysis no longer aliases it
  through the creator's post-initialization cache. Per-owner views share one
  root seal, use prepaid owner/exception indexes and have O((V+E) log V) total
  admitted work. Independent structure/flow/operand/guard/ABI/capture/recovery
  checks remain required.
- Fresh scope derivation and its independent verifier prove class creation's
  next must-reach ordered effect is the internal self Commit, before escape or
  invocation. Pinned runtime class creation installs function templates without
  invoking their bodies. Existing installation/cleanup/publication ports and
  immutable-storage checks remain intact. Native spelling is checked against
  the real class header and lexical scopes, including forwarding captures.
- **o0/4660 completes**, previously `kRecoveryGate / kFamilyEnclosure` in
  m4878 (read op3 PC6, guard op4 PC8). `reentry`, `accessors`, `completed_self`,
  and new nested/throwing member-closure fixtures publish. Two initializer-owned
  closure fixtures (`copies`, `throwing`) retain the more precise located
  `kRecoveryGate / kInitializerFamily` (projection10, m492 PC10 / m502 PC22).
  Their static-element emitter gap is not claimed as resolved; no engine-output
  differential exists for refused output. Published fixtures have35 ordinary
  Node differentials, including inherited setters, receiver/inner identity,
  re-entry and throws; all published outputs pass `node --check`.
- SDK target recompilation passes at default and O0 (24/24 methods matched in
  each). Exact bodies are0/24 and3/24 respectively; getInstance at O0 differs
  only by the dead zero load for `void 0`. Creator environment/debug names,
  regenerated function/literal identifiers, retained private materialization,
  prior predicate/control/register/async recovery account for the other exact
  differences. Full diffs and method-role explanations are retained, without
  normalization or an equality claim. Eleven fixture pairs compile in each
  mode: default41/45 and O0 30/45 method bodies identical. All22 O0 original/
  emitted raw scope probes run:20 pass and2 emitted probes retain the isolated
  unit adapter's `EvaluationError::kOwnership` gap. The default optimized
  cleanup probes remain unverified (`CleanupError::kHandler`). Production
  exporter + Node checks, raw scope/port checks and exact-bytecode comparisons
  are separate evidence layers.
- Full build passed; final serial source-regression **65/65**, focused class
  suite **18/18**, and broad sweep **227/241**, with exactly the14 documented
  pre-existing failures. Member scope/guard/owner/write/name/seal mutations,
  200/201/400/800 width and nested depth and exact/one-below budgets pass.
  Final logs are under `build/review/class-inner-members/`. Complete
  comparisons against wtbase **c5397500**: previous flags
  **533→534/620**, source **585→586/620**, no regressions, no complete-text
  changes. Only o0's manifest changes in each flag set. Peak measured engine
  RSS42,483,712 bytes on the final runs; the sum of the four largest child
  peaks is151,764,992 bytes (40-input harness has four workers). No commit,
  push or stash performed.
- Design and exact comparison index:
  [class-self-initialization-scope.md](class-self-initialization-scope.md#member-class-inner-consumption-2026-10-20).

## Completed-class availability: consumed continuation, member gate retained (2026-10-20)

- Added typed `CompletedClass` operand ports for verified classes without a
  class-valued public store. Fresh scope derivation and its independent verifier
  retain original class/UseId/operation identities and successful static-Commit
  dominance. Recovery rechecks the current source read, consuming action and
  exception edge. The saved member Reference supplies its evaluated base once
  for both the property input and the suppressed original call receiver.
  Public-store certificates keep their prior inventory; no export of a method
  result is passed off as a class publication. New indexes are shared/prepaid,
  with typed work/resource failures and O((V+E) log V) admitted analysis.
- o0/4660 advances from `kRecoveryGate / kClassInitializationPorts`
  (m5040 PC12) to **`kRecoveryGate / kFamilyEnclosure` (m4878 op4 PC8)**.
  This is getInstance's guarded self-cell read (op3 PC6). Its owner is in the
  certificate, but the emitted member has no class-inner scope projection yet.
  Resolving it through the creator's later cache would break re-entrant reads
  during static initialization, so it remains refused. **No o0 text is
  published; target SDK recompilation/Node acceptance is not claimed.**
- Two private completed-class fixtures publish and pass Node syntax plus
  original-vs-engine-output differentials (identity/receiver and throwing call).
  The requested `export class S ... return S.inst` fixture asserts the member
  gate; the early-exposure fixture asserts a typed syntax/name gate. Scope and
  recovery mutations cover lost/wrong ports/value/use, early cache/read/action,
  and changed exception routing. 200/201/400/800 widths pass exact work/byte
  limits and one-below resource refusal. The negative exported-self fixture's
  unit mode checks certificates; its complete production gate is asserted by
  the exporter test, since the synthetic enclosure adapter has no module loads.
- Full build passed. Serial source-regression **65/65**; focused class tests
  **16/16**; call-reference/spread/guarded-call checks **8/8**;
  requested broader sweep **225/239**, with exactly the 14 documented
  pre-existing failures and no new failure. The initial new test-adapter failure
  and the corrected final runs are both retained under
  `build/review/completed-class/`.
- Fresh OLD/NEW 40-input cohorts against wtbase **5a1dbcaf**: **533/620**
  previous flags and **585/620** source, unchanged complete sets, zero process
  failures, zero text drift. The only changed file in either export is
  `o0/manifest.json` (only row 4660). Final measured engine RSS peaks are below
  44 MB; the conservative sum of the four largest per-input peaks stays below
  160 MB for each flag set.
- SDK comparisons reuse grouping_bytecode.py's pinned compiler hash/options
  and retain unnormalized disassembly diffs. New fixtures: default **8/8**
  method bodies identical; O0 **6/8**, with the two creator differences being
  private materialization copies/register placement. Physical table/string
  offsets differ. All four O0 original/emitted raw port probes pass; the four
  default optimized cleanup probes remain explicitly unverified (kHandler),
  not counted as proof. No commit, push or stash.
- Diagnosis, obligations and remaining per-member projection:
  [class-self-initialization-scope.md](class-self-initialization-scope.md#completed-class-continuation-2026-10-20).

## Generic parameter-initializer expressions: o20 publishes (2026-10-20)

- Added a sealed conditional expression-default proof and independent raw,
  syntax and recovery verifiers. Original argument/undefined-test/initializer/
  conditional commit identities and each caller exception remain separate.
  Live module/capture reads and their HoleGuards remain binding reads, including
  getter order and TDZ. Later parameters and body-local dependencies refuse.
  Native signature length is verified against ABC metadata; no ABI check is
  weakened and no new source premise is introduced.
- Existing literal/captured/cell-default projections retain priority and text.
  The new path uses shared region/phi indexes and explicit stacks, with prepaid
  retained input/certificate/names/flow buffers and typed resource/work failures.
  200/201/400/800 raw proof costs are linear; exact limits and one-below failure,
  block splitting, wrong ownership/order/commit/guard/catch and recovery mutations
  are tested. Unsupported initializer event protocols remain typed refusals.
- **o20/8166 IndicatorBarAttribute now publishes** with constructor defaults
  `SizeMode.Normal, 0, 0, -1, 1, VerticalAlign.Center`, `.length === 1`.
  The deferred initializer's module aliases are independently rebound through
  the actual record enclosure, preserving their real slots/names/TDZ domains.
  o0/4660 is unchanged at `kClassInitializationPorts` (m5040 PC12): getInstance
  needs a distinct completed-class availability port, not a fabricated export.
- Fresh OLD/NEW 40-input cohorts against wtbase **024e759c**: **532→533/620**
  previous flags and **584→585/620** source; zero regressions and zero text drift
  for every previously complete record. Only o20/8166's manifest row changes.
  Node syntax passes for its new output. Six generic fixtures also publish and
  pass independent original-vs-engine-output Node behavior tests; later-parameter
  defaults refuse. The static-self constructor fixture checks native length,
  construction, getter order and explicit provided arguments.
- Pinned SDK/compiler identity, exact commands and full disassembly diffs are
  retained. Twelve generic fixture recompilations: **6 identical / 6 different**
  full disassemblies; **24/30 identical method bodies**. Differences are physical
  pool offsets, private copy moves and the initialized creator capture's inert
  source-let guard. o20: all **15/15** methods are paired by source member role
  or original enclosing definefunc relation; **11/15 O0 bodies identical**,
  including m8638, all eight accessors and both callbacks. Remaining bodies and
  default-optimized output are recorded as different, with semantic explanations
  in the design note; no register/branch/exception normalization is used.
- Full build passes. Final serial source-regression **65/65**; focused tests
  **4/4**; requested broad sweep **221/235**. Its 14 failures exactly match
  the supplied pre-existing set (family_source_cli, tree_structure, try_tree
  and source, derived_cells and source/unguarded, class_tree_source and the
  six captured_receiver variants). An earlier run correctly rejected producer
  hashes changed by concurrent relinking; it is invalid acceptance evidence.
  The final runs are quiescent, with regenerated receipts and unchanged producer
  hashes after the test-registration-only CMake update. No check was weakened.
- Final 80 engine processes all exit zero. Observed peak RSS is **42,385,408
  bytes** previous flags / **41,598,976 bytes** source. Summing the four largest
  engine peaks gives conservative concurrent-engine bounds **145,080,320 /
  151,814,144 bytes**; each engine includes its internal workers.
  Full logs, exact SDK diffs, manifest changes and machine-readable acceptance
  are retained under `build/review/parameter-expressions/`. Design:
  [parameter-initializer-expressions.md](parameter-initializer-expressions.md).
  No commit, push or stash.

## Class-self increment 6: effectful member defaults diagnosed; gates retained (2026-10-20)

- **No new completion.** o20/8166 remains `kRecoveryGate / kMemberAbi`,
  constructor m8638, declared `.length = 1` / recovered `.length = 7`.
  Its seven visible parameters are one required parameter followed by defaults
  `SizeMode.Normal`, `0`, `0`, `-1`, `1`, `VerticalAlign.Center`.
  The first fallback is a live guarded **module** read plus property access,
  not a direct captured-cell default. No rest/destructuring/arguments-tail gap
  was found. The final default performs a global lookup and property access.
- Production raw-IR probing identifies the first discovery refusal: the arm has
  module-read/guard/property-read events and exceeds the constant/negation arm
  representation in `default_candidates.cc`. Later constant defaults are
  intentionally not projected past that uncertified boundary. Increasing the
  limit would not suffice: signature construction/verification and ABI admit
  only literals or proven capture references, and parameter recovery lacks a
  certificate for these effectful expression events and their caller exits.
  The design checkpoint records the generic parameter-expression extension
  required across those layers. No ABI or ownership check was relaxed.
- Added a real pinned-es2abc fixture and production-graph/source regression
  asserting the honest **1/7** member-ABI gate; forged property-as-constant
  initializers are rejected even with falsified pure effects. All changes are
  tests/build registration/documentation; production behavior is unchanged.
- o0/4660 remains `kRecoveryGate / kClassInitializationPorts` at m5040 PC12.
  Its creator m4850 exports the result of `getInstance()`, not the class; a
  distinct completed-class availability correspondence is still needed. No
  publication port is fabricated from that export. Neither target publishes,
  so there is no target engine-output Node differential or target bytecode
  equivalence result in this round. `tree_failure.mjs` remains correct.
- Both fresh 40-input cohorts against wtbase **024e759c** have no process
  failures: **532/620** previous flags and **584/620** source. Source and
  manifests are all byte-identical (3,653 / 3,809 files including 40 manifests).
  There are no regressions, new completions, or diagnostic changes.
- Full build passes. Serial source-regression **65/65**; focused new/boundary
  tests **3/3**; class-self fixtures **12/12** within the requested sweep. The
  sweep is **219/233**, with exactly the 14 documented pre-existing failures
  (no additions or omissions). Existing fixture Node differentials and
  round-trip tests pass; the new fixture source also passes `node --check`.
  `git diff --check` passes. No commit, push or stash.
  Evidence: `build/review/class-self6/`; details and next proof obligations in
  [class-self-initialization-scope.md](class-self-initialization-scope.md).

## Class-self increment 5: initialization ports consumed; constructor ABI gate (2026-10-20)

- **o20/8166 is still incomplete.** Its m8556 initializer now passes the common
  scope/semantic path with the real outer captures. Finishing the class next
  refuses constructor **m8638**: original `.length = 1`, recovered signature
  `.length = 7`. This is a located `ClassSelfError::kRecoveryGate /
  Projection::kMemberAbi` with both lengths, not a relaxed ABI check. Its native
  default-parameter recovery is the next obligation. o0/4660 remains at m5040
  PC12's initialization/completed-class-availability gate. No target source is
  published and no target recompilation equivalence is claimed.
- A sealed, independently re-derived `ClassInnerScopeProof` now admits the real
  immutable inner scope through structure, TreeFlow, cell and recovery checks.
  OriginalFlow/RecoveryFlow retain distinct internal initialization, static
  Before/Commit/exception and public publication ports. The allocation's intrinsic
  success stays before static initialization; it cannot use the whole ClassExpr
  completion. Every recovery proposal rechecks the original roles, cleanup,
  exception destination, physical public writes and Commit dominance.
- Private source caches remain separate materializations: actual original stored
  values and private units are checked, and any retained cache definition must
  follow static Commit. A shared operation/definition index avoids per-class CFG
  scans. Public read timing uses shared dominance/effect and binding indexes.
  Buffers are admitted before allocation, with exact byte/work and one-below
  tests at **200/201/400/800**. No new source premise is introduced.
- Four real fixtures publish: self, outer, branches and constructor_throw. Their
  actual engine output passes Node syntax and **16** ordinary-call/descriptor/
  exception-trace differentials, including inherited prototype setters. Native
  own fields and ordinary static Set remain distinct. Reentry/accessors/copies/
  closure-bearing throwing cases keep `kFamilyEnclosure`; outer_tdz keeps
  `kCaptureEnclosure`. Member/descendant inner-name projection is still missing,
  so no post-class creator cache is used to fake static re-entry semantics.
- SDK es2abc SHA-256 `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`;
  matching records, `--module --merge-abc --extension=js`, default and O0.
  Four-fixture exact full-disassembly comparison is **1 identical / 7 different**;
  per-method **18 identical / 6 different**. No normalization is applied.
  Differences are private result aliases/register allocation, physical pool
  offsets and the outer binding's recovered HoleGuard diagnostic name. All
  constructor/initializer bodies otherwise retain their operations and cleanup;
  the design checkpoint explains each difference. O0 is also checked against
  the actual fixture ABC methods and independently re-verifies all **8/8** raw
  scope/cleanup/port proofs. Default optimized cleanup proofs remain **8
  unverified**, with existing `CleanupError::kHandler` (1); they are not passes.
- Full build passes; serial source-regression **65/65**, focused suite **12/12**.
  Requested broad sweep is **209/223**; its 14 failures exactly match the
  documented pre-existing set (family_source_cli, tree_structure, try_tree and
  source, derived_cells and source/unguarded, class_tree_source, six captured
  receiver variants). No new test failure or failing expectation was hidden.
  Fresh OLD/NEW cohorts against **1a7da988** retain **532/620 / 584/620**, no
  regressions, identical complete sets and all **3,613 / 3,769** non-manifest
  files byte-identical. Only o20/8166's diagnostic changes in either flag set.
  Evidence: `build/review/class-self5/`; checkpoint:
  [class-self-initialization-scope.md](class-self-initialization-scope.md).
  Measured process peak RSS across all 80 final cohort invocations is
  **42,598,400 bytes** (previous flags) / **42,106,880 bytes** (source), sampled
  with Darwin RUSAGE_CHILDREN in a fresh wrapper per engine process; every
  engine exits zero. Detached printing now rejects ordinary initializer captures
  without their creator enclosure and cannot choose an anonymous class for
  certified inner references. No commit, push or stash.

## Class-self increment 4: actual creator captures bound; publication still gated (2026-10-20)

- **Partial delivery: o20/8166 does not publish.** Its two ordinary initializer
  requirements now bind through m8392's actual CaptureTree, with real environment/
  storage identity, final creator names and unchanged TDZ domains. Aliases are
  lexical references, never copied values or fabricated initialized captures.
  Independent re-verification repeats the original capture binding and checks
  occurrence, storage, names, scopes, separate ports and cleanup correspondence.
- The sealed raw preparation survives until the existing two-phase creator
  scheduling supplies the actual source enclosure. Certified private class
  installation effects coexist with the original self store; no unrelated
  mixed-class shape is admitted. The real class task allocates the initializer
  syntax owner. Other successful preparations and Closed refusals are unchanged.
- o20 advances from `kRecoveryGate / kCaptureEnclosure` at **m8556 PC13** to
  `kRecoveryGate / kClassInitializationPorts` at **m8392 op100 PC261**, with
  `bound_outer: 2`. The common initializer verifier still rejects class-inner
  scope; joint OriginalFlow/RecoveryFlow for the private self Commit, initializer
  Before/Commit/exception and public Commit/TDZ is not implemented. It is not
  sound to identify these with the whole ClassExpr Commit. No gate is lifted.
  o0/4660 and its completed-class availability/getInstance obligation are unchanged.
- Eight real es2abc fixtures assert their exact publication refusal. `outer`
  now binds and reaches the ports gate; new `outer_tdz` keeps capture enclosure
  because native declaration-at-store fulfilment is unproved. Mutations cover
  wrong target/slot/domain/name, shadowing, cleanup and ports. Bound evidence
  round-trips through receipts and both JSON paths. Self-only and outer-capture
  widths **200/201/400/800** check exact work/minimum-byte admission and one-below
  refusal. Independent enclosure byte boundaries are **2,450,621 / 2,462,314 /
  4,830,181 / 9,589,301**, work **1,093,601 / 1,100,998 / 2,174,665 / 4,339,193**.
- Fresh OLD/NEW cohorts against **55aab71f** retain **532/620 / 584/620**, identical
  complete sets and every non-manifest byte (3,613 / 3,769 files). Only o20/8166's
  manifest changes; abc_semantic reports the same gate. No newly published class
  exists, so no engine-output Node or es2abc/ark_disasm equivalence is claimed.
  Design checkpoint: [class-self-initialization-scope.md](class-self-initialization-scope.md).
  Scratch evidence: `build/review/class-self4/`. No commit/push/stash.
- Full build passes. Final isolated serial source-regression is **65/65**,
  focused tests **10/10**, requested sweep **207/221**. All 14 sweep failures
  reproduce with rebuilt **55aab71f** baseline executables: family_source_cli,
  tree_structure, try_tree (+source), derived_cells (+source/unguarded),
  class_tree_source and the six captured-receiver variants. No failing semantic
  expectation was relaxed. The added bound-capture receipt test supplies its real
  working revision, and scale invocations use separate scratch directories;
  final acceptance runs execute sequentially to avoid shared-fixture races.

## Class-self increment 3: consumed initializer scope, explicit recovery gates (2026-10-20)

- Consumes `ClassSelfScopeProof` through the common FunctionTree builder on the
  certified failure path. Self reads now become immutable `kClassInner` symbols
  in a real class-inner source scope; original guard provenance stays attached.
  Ordinary outer cells remain typed capture requirements with their real
  addresses/domains. They are not fictional function captures or initialized
  aliases. Existing successful Closed paths stay unchanged.
- Before creator freeze, root-family demands merge into the real creator storage;
  prepared full owner ranges supply actual syntax owners. ClassSelfOrder binds
  the original internal self store, and ClassTree keeps separate internal/public
  ports plus original initializer dispatch/cleanup. Independent verification
  recomputes scope/storage, owner ranges, evaluation/bindings, lexical resolution,
  ports, cleanup and exactly-once read/guard correspondence. Ordinary printing
  and recovery reject these drafts; none is a ConstructedFunction.
- **m8556 PC13 now passes the internal-value leak:** two real class-inner tree
  references, ten allocated owners. o20/8166's first cause is
  `ClassSelfError::kRecoveryGate / Projection::kCaptureEnclosure`, because the two
  ordinary outer requirements still need the actual creator CaptureTree binding
  (including final spellings and TDZ domains). Demand forwarding alone does not
  establish it. Native class initialization/public-binding/cleanup event ports
  must then pass joint OriginalFlow/recovery on every projection before printing.
- o0/4660 advances to `kRecoveryGate / kClassInitializationPorts` at m5040 PC12:
  one initializer-tree self reference, 23 owners, five certified raw family reads.
  Additional member-family enclosure and the separate completed-class
  availability/getInstance result remain unresolved. No class-valued publication
  is fabricated from the getInstance export. **Neither record publishes yet.**
- Seven real es2abc fixtures assert the gate through the production record
  exporter as well as draft construction: outer capture enclosure for `outer`,
  class-initialization recovery ports for self/throwing/reentry/branches/copies/
  accessors. Mutations cover wrong scope/storage, mutable self, lost guard origin,
  a forged public port, owner collision and missing cleanup; receipt and both JSON
  paths round-trip the new gate. Exact 200/201/400/800 draft admission boundaries
  are **2,347,215 / 2,358,103 / 4,606,735 / 9,125,775 bytes**, work
  **1,445,501 / 1,452,838 / 2,864,716 / 5,708,978**; one-below refuses.
- Fresh OLD/NEW runs at baseline **9d77c21b** retain **532/620 previous flags /
  584/620 language-source**, identical complete sets and every non-manifest byte
  (3,613 / 3,769 files). Only o0/4660 and o20/8166 manifest causes/evidence change;
  abc_semantic agrees. No new engine-output Node differential or es2abc-equivalence
  result is claimed while publication is closed.
- Full build passes; focused tests **9/9**, serial source-regression **65/65**.
  The requested sweep is **87/95**: its eight failures all reproduce at
  **9d77c21b** (family_source_cli, class_tree_source and the six documented
  captured-receiver source variants). No expectations were weakened. The new
  exporter test uses a fresh temporary output directory per run, respecting the
  CLI's refusal to overwrite an existing export directory. Design/remaining gates:
  [class-self-initialization-scope.md](class-self-initialization-scope.md).
  Scratch logs, exact comparisons, fixture exports, budgets and baseline failure
  reproductions: `build/review/class-self3/`. No commit/push/stash.

## Class-self increment 2 continuation: verified scope view only (2026-10-20)

- **Partial delivery; the requested recovery gate is not reached.** Added
  `ClassSelfScopeProof` and independent fresh-input verification. The view gives
  occurrence/storage-bound `ClassInnerBinding` references with retained guards,
  full relative owner ranges, separate self/outer requirements, internal versus
  explicit public-store ports, original initializer dispatch and cleanup entries.
  Plan-local CellIds never establish cross-owner correspondence. Unlisted/stale
  owners cannot resolve a reference. It is not yet a TreeCapture/ClassExpr scope.
- Both real methods verify the view: m4850 has **23 owners / 5 references /
  2 inner + 2 outer requirements / 0 direct class-valued public stores**;
  m8392 has **10 / 2 / 1 + 2 / 1**. m4850's export receives getInstance's result;
  its retained class result still needs a distinct completed-class availability
  port. Both targets retain **kInternalValue > kMixed**, at m5040 PC12 and
  m8556 PC13. No recovery gate, source admission or publication is claimed.
- The accessor-before-initializer order is justified under a private must-reach
  installation corridor, fresh home identity and resolved constant keys. The
  pinned runtime defines accessor descriptors without invoking their functions;
  the frontend emits class-name initialization, missing properties, then static
  initialization. New `accessors.js/.abc` exercises the combination. Existing
  ClassTree mixed-definition/initializer and ClassSelfOrder/Closed restrictions
  remain intact until source preparation consumes the evidence. Details and
  runtime/frontend citations: [class-self-initialization-scope.md](class-self-initialization-scope.md).
- All new buffers are prepaid; shared per-input effect/constant/prototype indexes,
  sorted occurrence/address joins and indexed reference lookup avoid per-read CFG
  walks. Exact 200/201/400/800 scope-view admission boundaries are **99,150 /
  99,468 / 183,230 / 351,390 bytes**, with work **60,194 / 60,474 / 116,482 /
  229,858**. One-below memory/work and verifier-work refusals pass. Mutation
  coverage includes unlisted owners, wrong storage, weakened outer identity,
  missing requirements/installations, forged commit ports, a creator read moved
  before completion, broken cleanup and exhausted budgets.
- Full build passes; serial source-regression **65/65**; focused tests **8/8**.
  Requested class/static/initializer/family/capture/receipt/manifest sweep:
  **86/94**. Its eight failures all reproduce at **19b5b561**: family_source_cli,
  class_tree_source, and the six documented captured-receiver source variants.
  No expectations changed. Seven real es2abc fixtures cover the raw certificate
  and scope view; they still assert the Closed refusal, **not** kRecoveryGate.
  No new engine-output differential is claimed while publication stays closed.
- Fresh OLD/NEW exports using `eval_cohort.py` and `cmp_cohort.py` retain
  **532/620 previous flags / 584/620 source**, identical complete sets and all
  non-manifest bytes (3,653 / 3,809 files). Only **o0/4660 and o20/8166** gain
  nested `scope_view` diagnostics on both JSON paths and abc_semantic; every first
  cause stays unchanged. Receipt/JSON positive and negative round trips pass.
  Scratch evidence: `build/review/class-self2/`, including exact whole-directory
  comparison, target probes, disassembly, budgets and baseline reproductions.
- Remaining increment 2: consume the view in real initializer-family binding,
  merge requirements into creator storage before freeze, allocate actual syntax
  owner ranges, prove class-inner spelling/enclosure, and project the member/
  initializer/cleanup events through ClassSelfOrder and ClassTree. Only then may
  a truthful pre-publication recovery gate replace kMixed. No commit/push/stash.

## Class-self initialization: raw proof delivered; scope preparation unfinished (2026-10-20)

- **Partial delivery of the requested increments 1–2: increment 1 only.** Added
  occurrence/storage-bound `ClassSelfInitializationProof`, independent re-derivation,
  complete member/descendant capture and writer coverage, retained guards and
  exception exits, original initializer dispatch and cleanup pop/rethrow evidence.
  The shared creator-occurrence type is extracted without changing its identity.
  `ResolveClassInitializerContext` reuses the Closed reader's occurrence checks;
  the existing Closed reader, ClassSelfOrder and all successful plans are retained.
- Failure-only diagnostics verify both targets: **o0/4660 m4850 -> m5040**
  (18 family roots, 5 self reads, 4 incoming-cell records, 1 cleanup) and
  **o20/8166 m8392 -> m8556** (10 roots, 2 self reads, 3 incoming-cell records,
  1 cleanup). Both JSON paths and abc_semantic expose the raw certificate status.
  First causes remain `SemanticProofError::kInternalValue > InternalValueReason::kMixed`
  at **m5040 PC12 / m8556 PC13**. **No recovery gate or publication is claimed.**
- Increment 2 still needs real class-inner capture targets/scope, non-self demand
  forwarding before creator freeze, full owner ranges, and internal-vs-public
  commit/unwind ports through the source tree. m8392's eight accessor methods
  at PCs74–235 coexist with its PC261 initializer; current ClassTree still rejects
  combined definitions/initializer placement. Raw family preparation is write
  evidence only and does not waive that check. The exact boundary is recorded in
  [class-self-initialization-scope.md](class-self-initialization-scope.md).
- Full build passes; serial source-regression **65/65**; new tests **8/8**.
  Six real es2abc fixtures cover self construction, static-block outer access,
  read-only reentry, throwing initialization, branches and copies. Mutations cover
  storage/occurrence, guard/exception, ordering, omitted/extra roots and descendants,
  plus a valid decoded-body self-write. Original ABC files are unchanged.
  Exact 200/201/400/800 byte boundaries are **92,796 / 93,030 / 160,076 / 294,636**;
  work boundaries **56,513 / 56,782 / 110,601 / 219,577**; one-below refusals pass.
  Engine-output differential/recompile acceptance remains gated with increment 2/3.
- Requested CLI/class/static/initializer/family/capture sweep: **150/158**.
  All eight failures reproduce with rebuilt wtbase **1d8326e8**:
  `family_source_cli_test`, `class_tree_source_test`, `captured_receiver_source_test`,
  `unguarded_captured_receiver_source_test`, `reversed_captured_receiver_source_test`,
  `unguarded_reversed_captured_receiver_source_test`,
  `reversed_initialization_captured_receiver_source_test`,
  `unguarded_reversed_initialization_captured_receiver_source_test`.
  No expectations were weakened or changed.
- Both fresh 40-input cohorts match wtbase in complete sets/statuses and all
  non-manifest bytes: **532/620 previous flags (3,653 files)** and **584/620 source
  (3,809 files)**. Only the two target manifests gain raw diagnostic fields;
  all first causes remain unchanged. CLI peak RSS over all 40 inputs:
  **41,631,744 bytes previous / 41,697,280 bytes source**. No cap/contract/ISA
  ledger change. Logs, exact comparisons and baseline reproductions:
  `build/review/class-self/`. No commit, push or stash.

## Next eligible track: class-self scope design only (2026-10-20)

- At HEAD / built wtbase **1d8326e8**, no additional small, premise-free
  implementation was established outside the parked/previously ruled-out set.
  Chose the largest eligible shared L track: **o0/4660 and o20/8166**, class-self
  initialization scope, upper bound two. The five-line choice, fresh candidate
  evidence, concrete joint proof/types, three gated increments and planned tests
  are in [class-self-initialization-scope.md](class-self-initialization-scope.md).
  No production code, tests, fixtures, contract, ISA ledger or admission changed.
- Fresh probes: m5186's loop0/header block7 has distinct exits39 and33 (39 then
  reaches33); the missing obligation is a common exit frontier preserving original
  edges/copies, not permission to replace an exit ID. m16784 joins CapturedDepth0
  with allocated EnvironmentId0 at original PC275 / working PC272; equal numeric
  IDs do not prove storage identity. m37881 reaches the normal try-exit/pending
  follow check at control_verify.cc:147. m58418's PC18 closure prelude still
  precedes the Value IR/environment inputs required by the rest certificate.
  These are not adapters to existing sealed facts. Parked paths remain untouched.
- The class-self design retains Round76's **self store before initializer call**
  evidence. It adds no claim that the outer publication binding is initialized.
  Proposed proof joins readonly transitive storage, guard, native class-inner
  name/scope, initializer-family captures, internal-vs-public commits and cleanup
  unwind; no permissive Closed-reader switch or fake FunctionSelf/capture owner.
  Existing refusal remains until independent tree/original/recovery checks close.
- Fresh 40-input exports match wtbase byte-for-byte: **3,653 files, 532/620**
  previous flags; **3,809 files, 584/620** source. Thus **36** source records
  remain incomplete (35 refused, one partial), rather than the request's 37.
  Complete/incomplete sets, first causes, text, positions and manifests unchanged.
- Full build passes; existing serial source-regression **65/65**. Existing
  CLI/corpus/failure/receipt/manifest sweep **78/79**; only
  `family_source_cli_test` fails (owner/origin arena at CMake line77), reproduced
  using rebuilt **1d8326e8** abc_semantic. No expectations were changed.
  New proof, mutation, budget and Node tests are **planned, not implemented or
  claimed passing**. Scratch probes, exact output comparison and baseline evidence
  are in `build/review/next-choice/`. No commit, push or stash.

## Decision predicate literal commits (2026-10-20, uncommitted)

- Chose the smallest fresh nonparked gap: **o2/10579 m11217**, an independently
  verified literal's PropertyId commit inside a compound selection predicate.
  The five-line choice, quoted ABC-only IR, rejected alternative and proof are
  in [decision-literal-commits.md](decision-literal-commits.md).
- TreeFlow's decision operand walk omitted the kInitializer/PropertyId case;
  op46 PC117 fell through to kPlacement despite the existing literal proof.
  It now checks the exact retained initializer and original commit origin.
  Unique placement, allocation membership, key/value, order, exceptions and
  recovery remain independently checked. No builder/evaluation admission,
  printer, source contract or parked protocol change; no new buffer or scan.
- **o2/10579 completes under both flag sets**. Fresh cohorts vs rebuilt wtbase
  **80515095**: **531 -> 532/620** previous, **583 -> 584/620** source.
  Only that record's manifest changes; three new source/position files per mode.
  All existing source, positions and other files stay byte-identical. Both new
  outputs pass `node --check`; no parked record's diagnostics change.
- Full build passes; serial source-regression **65/65**; new tests **2/2**;
  focused tree/decision/logical/literal/recovery/guard tests **13/13**.
  Real es2abc fixture + engine-output Node differential: **288 scenarios / 12
  observed mutations**, covering short-circuiting, getters/throws, receiver,
  callee replacement, nested literals and an inherited setter that must not run.
  Unit mutations reject missing/double/wrong/reordered property correspondence
  and wrong execution edge/disposition; copies and block-split prefixes pass.
- Exact TreeFlow budgets at 200/201/400/800 predicates are bytes
  **1983817/1993697/3959817/7911817**, work
  **879495/884187/1762965/3538277**. One below refuses. Full source cohort maximum
  reported CLI peak RSS **39,436,288 bytes**; no cap changed.
- Sweep **145/154**. All nine failures reproduce on freshly rebuilt **80515095**:
  `family_source_cli_test`, `literal_construct_test`, `mixed_literal_test`,
  `phased_literal_test`, `literal_closure_source_test`,
  `unguarded_literal_closure_source_test`, `derived_literal_receiver_source_test`,
  `unguarded_derived_literal_receiver_source_test`, `decision_snapshots_source_test`.
  No stale expectations were changed. Logs, per-test baseline commands, complete
  file comparison, red/green tests and RSS report: `build/review/next-slice/`.
  `git diff --check` passes. No commit, push or stash.

## Guarded reference phi arms (2026-10-20, uncommitted)

- ABC-only diagnosis distinguishes the two targets; full quoted IR and proof are
  in [guarded-call-references.md](guarded-call-references.md). o5/28303's Use257
  reads op33's retained result v82, not the guarded TimeUtils read. Its earlier
  read/guard ancestor is propagated into the diagnostic. A throwing selection
  feeding a nonthrowing copy still lacks a transitive exception summary; that
  phased path and its module-atom exclusion are unchanged and parked.
- Implemented the smaller o5/49599 gap: normal evaluation already owns verified
  cell-guard dependencies, while phi-use/tail indexing counted them as foreign.
  The additional view is seeded only by an original unmet member Reference and
  otherwise rejected phi inputs. Fresh cell/storage identities, unique guard,
  raw predecessor-event flow, guard dominance before the exact phi edge, caller
  exception correspondence and the existing all-path inert tail are re-proved.
  No foreign event/copy/divergence is crossed. The independent evaluation
  verifier reconstructs the view before unchanged selection/TreeFlow/recovery
  checks. Guards, source TDZ ownership and catch-state refusals remain; no new
  premise or initialized-cell fact. No printer or phased-composition change.
- **o5/49599 m50922 PC297 completes under both flag sets**. o5/28303 m28799
  remains unchanged: source PC620/op231 `kNotInline > kRoot >
  kCrossRegionValue > GuardedCallError::kUse`, read20 PC56/guard21 PC58/Use257;
  previous flags keep the original kMultipleExits at PC1146.
- Full build passes; serial source-regression **65/65**; new tests **2/2**;
  focused guard/phi/module/phase tests **9/9**. Real es2abc fixtures yield
  **48 Node differential scenarios / 15 observed mutations**, covering captured
  let/const arguments and callees, early TDZ, initialized imported receiver,
  getter/throw/order/receiver/callee replacement and live cell writes. The early
  capture fixture keeps its existing ScopeError under previous flags; it is not
  counted as a differential pass there. See the fixture README for compiler
  identity/commands/hashes and the unclaimed cyclic-module boundary.
- 200/201/400/800 exact build bytes:
  **3517953/3535517/7030753/14056353**; exact work:
  **1531892/1539700/3083728/6209397**. One byte/work unit below refuses.
  Mutation oracles also reject wrong/missing consumption, misplaced/dropped
  guard ownership, wrong exception correspondence, duplicate guard evidence and
  foreign events. Canonical copies and block-split phi transport are exercised.
- Both 40-input cohorts against rebuilt/current **0d9a1707**: **530 -> 531/620**
  previous flags, **582 -> 583/620** source. Only o5/49599 changes in manifests;
  all existing files except o5's manifest are byte-identical, including every
  previously complete source and position map. Three newly published files per
  mode; both new sources pass `node --check`. Source cohort maximum CLI peak RSS
  is **39,845,888 bytes**; no cap changed.
- Required sweep **136/149**. All thirteen failures reproduce with rebuilt
  baseline **0d9a1707** executables: `family_source_cli_test` (owner/origin arena),
  `unguarded_derived_cells_source_test`, `unguarded_literal_closure_source_test`,
  `unguarded_derived_literal_receiver_source_test`, `captured_receiver_source_test`,
  `unguarded_captured_receiver_source_test`, `unguarded_forwarded_receiver_source_test`,
  `reversed_captured_receiver_source_test`, `unguarded_reversed_captured_receiver_source_test`,
  `unguarded_reversed_forwarded_receiver_source_test`,
  `reversed_initialization_captured_receiver_source_test`,
  `unguarded_reversed_initialization_captured_receiver_source_test`, and
  `unguarded_reversed_initialization_forwarded_receiver_source_test`.
  No stale expectations or behavioral checks changed. Logs, per-test baseline
  evidence and cohort comparison are in `build/review/guarded-references/`.
  `git diff --check` passes. No commit, push or stash.

## Deprecated ISA evidence: all 47 variants (2026-10-20, uncommitted)

- Evidence-only slice based on **41f6b2a1** (HEAD and rebuilt wtbase).
  No production code, semantic policy, opcode admission or RuntimeEvidence
  changes. All 47 have real C++/deprecated dispatch and assembly implementations;
  46 have baseline handlers. AOT metadata/lowering gaps are recorded separately;
  none has an all-path NonExecutable proof. Full per-variant file:line/hash
  citations and known ID32/class-literal path differences are in
  [isa-deprecated-evidence.md](isa-deprecated-evidence.md).
- The test-only two-pass ABC writer gains an explicit, closed profile choice;
  its default 12.0.6 output is preserved. **282 ABCs** (47 x six profiles) are
  checked against SDK `ark_disasm`, production `abc_decode` and the per-op
  coverage probe. Profiles 9/11.0.2 decode and retain UnsupportedProfile;
  each modern profile has **11 raw successes / 36 UnsupportedInstruction**
  refusals. Raw roles/effects/commit/exception, record status and available causes are retained.
- New CTest `isa_deprecated_evidence_test` has four Python cases: full catalog/
  profile fixtures, real corpus decoder, stale/missing/width/prefix/support
  mutations, exact 200/201/400/800 byte boundaries, raw-lift scaling and profile
  layout. Together with `isa_coverage_test`: **2/2**. Independent review reran
  the four cases successfully, with no important findings. No VM execution,
  historical frontend emission, high-ID path equivalence or full class/
  generator/module protocol execution is claimed; oracle columns stay empty.
- Regenerated matrix: **712 ABCs / 1,312,780 instructions**, zero probe failures.
  Fresh before -> after: **145 -> 155 SupportedUnverified**, **159 -> 149
  Unmeasured**, **28 NonExecutable unchanged**; other classes including
  SupportedVerified remain zero. Ten deprecated scalar/environment variants
  satisfy the existing limited raw-lift + complete-record rule; the other
  37 remain Unmeasured. All 47 still have zero exploration-cohort occurrences
  and zero current first-refusal impact. JSON/JSONL stays untracked in build/.
- Full build and serial source-regression **65/65** pass. Both 40-input cohorts
  remain **530/620** previous flags and **582/620** source. **All 3,647 / 3,803
  files are byte-identical** to rebuilt wtbase, including manifests, partial
  output and position maps. Evidence is in `build/review/isa-deprecated/`.
- Required `isa|cli|corpus|failure|_receipt|manifest|decode` sweep: **89/90**
  (all **8 ISA tests pass**). Its only failure is the documented
  `family_source_cli_test` owner/origin-arena assertion, reproduced directly
  with rebuilt **41f6b2a1** `abc_semantic`. No stale expectations or behavioral
  assertions were changed. Builder byte boundaries for 200/201/400/800 repeated
  instructions are **57536/57798/109936/214736**; one byte below each refuses.
  `git diff --check` passes. No commit, push or stash.

## Cell lifetimes over verified for-of (2026-10-20, uncommitted)

- Fixed o5/28303 m28799's `CellLifetimeError::kControl`: the lifetime checker
  now threads and independently re-verifies ProtocolOwned ownership plus the
  existing ForOfEmissionView. Native done edges retain the original LoopId
  scope instead of adding a lexical arm. Close units retain certified
  completion ports, without a source scope or transparent-handler treatment.
  Optional block mappings require every cell allocation/access to have a real
  visited scope; skipped blocks never default to function scope. Original
  environment/activation, scope-escape, catch and tree-declaration checks remain.
  No printer, async or close/recovery admission change. See
  [for-of-cell-lifetimes.md](for-of-cell-lifetimes.md).
- Target advances, does not complete: m28799 **op231 PC620**, now
  `FunctionTreeError::kExpression > ExpressionError::kUnsupportedOperation >
  CallPlanError::kReference > CallReferenceError::kNotInline >
  EvaluationKind::kRoot > TemporaryReason::kCrossRegionValue >
  GuardedCallError::kUse` (read op20 PC56, guard op21 PC58, Use257).
  Parked. Previous flags keep `kMultipleExits` at PC1146, TryId0/H1171.
- Real es2abc callback fixture: **34** engine/original Node cases for captured
  accumulator/helper identity/isolation, iterator effects and throw-driven
  close failures; source passes Node syntax and an accumulation mutation is
  observed. Direct body-cell recovery, explicit break/return close ownership,
  and explicit body-throw evaluation shapes remain typed negative fixtures;
  they are not claimed as successful engine differentials.
- Exact 200/201/400/800 graph byte boundaries:
  **519944/521012/733544/1164840**; work:
  **5181629/5186561/6168349/8141377**. Proof mutations, register/copy/block
  variants, ordinary control, cells and phased initialization tests pass.
- Both 40-input cohorts against **85d86079**: **530/620** previous flags,
  **582/620** source unchanged; zero status regressions or source/entry/method
  position drift in complete records. Only source o5/28303's diagnostic moves;
  previous-flag manifests are unchanged. Baseline HEAD and executable freshness
  checked against the baseline build-log start.
- Full build, focused **8/8** checks and serial source-regression **65/65**
  passed. The ordinary composition test also resolves the projected control
  unit to its real block and requires an explicit scope; it cannot pass by
  comparing two absent mappings. The TimeUtils CLI/manifest test now asserts
  PC620 and the exact guarded-reference cause/evidence, replacing the stale
  unlocated lifetime/binding expectation. Requested sweep **156/166**; all ten
  failures reproduce with baseline **85d86079** executables rebuilt:
  `family_source_cli_test` (owner/origin arena assertion), `derived_cells_test`,
  `derived_cells_source_test`, `unguarded_derived_cells_source_test`,
  `captured_receiver_source_test`, `unguarded_captured_receiver_source_test`,
  `reversed_captured_receiver_source_test`,
  `unguarded_reversed_captured_receiver_source_test`,
  `reversed_initialization_captured_receiver_source_test`, and
  `unguarded_reversed_initialization_captured_receiver_source_test`.
  Baseline family CLI was run directly because its paired-root CTest is not
  registered. Fresh review found no important correctness/accounting issue.
  Build, accepted test logs, comparisons and baseline evidence are under
  `build/review/for-of-cells/`. `git diff --check` passes. No commit, push or stash.

## Private declaration prefix before native rest (2026-10-20, uncommitted)

- o32/53454 m54264 `findProperties`: PC0 environment allocation, PC14 helper
  creation, PC23 fresh-cell store, PC25 COPYRESTARGS(1). The order proof now
  distinguishes private declaration instantiation from observable work, using
  the real creator's verified environment/storage identity and a closed CFG
  cut. Calls, early escape/read, outer-cell stores, argument-window mutation,
  scalar argument observation and repeated rest allocation remain refused.
  Residual order/captures, fresh arrays, .length, ABI and recovery are unchanged;
  async-prelude admission is untouched. The independent verifier re-derives
  typed declaration events and charges its comparison work. Syntax failures
  retain RestOwnershipError and the available PC.
- Target advances, does not complete: --language-source now stops at
  **FamilyEnclosureError::kStructure** (no published location; scratch probe:
  **m53795 `f`, TreeStructureError::kBinding**). Previous flags stop at
  **ArrayInitializationError::kContract**, m54291 `getProperty`, no PC.
  These downstream refusals are parked. See [rest-declarations.md](rest-declarations.md).
- Real es2abc positive fixture: **48** Node differential scenarios for private
  helpers and captured ordinary parameters, freshness/isolation, argument and
  body getters/throws, missing/undefined arguments and length 1. Three emitted
  signatures recompile with COPYRESTARGS(1) and two formal slots. A rest-to-
  ordinary-parameter mutation is detected. The exact captured-rest helper
  fixture remains a separately asserted **kArgumentUse** refusal for its raw
  scalar-to-cell staging; it is not counted as a successful source differential.
  Pinned compiler identity/hash/options and adaptation are in the fixture.
- Unit proof/verifier mutations and exact 200/201/400/800 byte/work boundaries
  pass; a register/copy/block-split variant passes. The checker borrows charged
  topology; its 200/201/400/800 declaration cases use **9485/9532/18885/37685**
  bytes and **10618/10671/21218/42418** planner work. Verification additionally
  charges one comparison per declaration event. All buffers are prepaid.
- Both 40-input cohorts versus **f1a0cb7e**: **530/620** previous flags and
  **582/620** source unchanged, no regression or text/position-map drift in
  previously complete records. Only o32/53454's diagnostic changes per flag set.
- Full build passed; stable-binary serial `ctest --preset source-regression -j 1`
  **65/65**; focused rest/unit/Node/recompile/CLI tests **4/4**. The existing
  for-in CLI expectation now asserts the exact downstream refusal per contract
  and retains CLI/manifest equality. Requested sweep **124/133**; all nine
  failures reproduce at **f1a0cb7e**: `family_source_cli_test` (owner/origin
  arena assertion), `snapshot_syntax_test`, `snapshot_syntax_source_test`,
  `captured_receiver_source_test`, `unguarded_captured_receiver_source_test`,
  `reversed_captured_receiver_source_test`,
  `unguarded_reversed_captured_receiver_source_test`,
  `reversed_initialization_captured_receiver_source_test`, and
  `unguarded_reversed_initialization_captured_receiver_source_test`.
  Baseline snapshot tests were rerun after building their producer; the baseline
  family CLI was run directly because its paired-root CTest is not registered.
  Final build, accepted test logs, cohort comparisons and baseline reproductions
  are under `build/review/rest-prefix/`. `git diff --check` passes. No commit,
  push or stash.

## Cross-plan lexical-cell stores (2026-10-20, uncommitted)

- Fixed o18/56008 m56581 PC108: the discovery plan's Cell2 and the final
  demanded plan's Cell3 both denote incoming depth0/slot8. The old store check
  reused Cell2 against the final flow and incorrectly expected Symbol5 rather
  than the verified Symbol6. The join now uses original operation and resolved
  environment/allocation storage identity, with independent stored-input,
  target, source-write, Commit and exception correspondence checks. Owner,
  Language-domain, store and TDZ obligations remain. No source naming or
  printer change. See [capture-binding.md](capture-binding.md).
- The target completes under --language-source. Both 40-input cohorts against
  **d233bd54**: **530 -> 530/620** previous flags, **581 -> 582/620** source.
  No status regressions or text/entry-position/method-position drift in any
  previously complete record; only source o18/56008's manifest changes.
  Previous flags keep the original capture-initialization refusal
  (m56553 PC99), which this slice does not change. New output passes Node syntax.
- The pinned es2abc fixture reproduces the old FamilyWriteError::kStore and
  passes **42** original-source / engine-output Node scenarios: hoisted
  writers, inserted/permuted descendant demands, live updates, throwing RHS,
  early TDZ (constructor and trace), and per-call cell isolation. A wrong-store
  behavioral mutation is observed. Unit mutations reject wrong depth/slot,
  forged references, RHS/operand/address substitutions, missing writes,
  forged Commit and missing exception exits. Exact byte/work limits pass at
  **200/201/400/800** stores and demands. For one retained store with those
  demand counts the checker uses **395 bytes** and **290/291/490/890** work;
  it borrows the charged final binding table and scans it once.
- Full build passed; serial `ctest --preset source-regression -j 1`
  **65/65**; focused lexical-store/class-context/Node tests **3/3**. Requested
  CLI/corpus/failure/receipt/manifest/ISA/capture/lexical/family/cell/scope
  sweep **136/146**. All ten failures reproduce with **d233bd54**:
  `family_source_cli_test` (owner/origin arena assertion), `derived_cells_test`,
  `derived_cells_source_test`, `unguarded_derived_cells_source_test`,
  `captured_receiver_source_test`, `unguarded_captured_receiver_source_test`,
  `reversed_captured_receiver_source_test`,
  `unguarded_reversed_captured_receiver_source_test`,
  `reversed_initialization_captured_receiver_source_test`, and
  `unguarded_reversed_initialization_captured_receiver_source_test`.
  The baseline has no paired-root CTest registration for the family CLI, so
  its unchanged CMake test was also run directly with the baseline executable
  and paired sample. No expectations were relaxed. `git diff --check` passes.
- Fresh OLD/NEW cohort exports, comparisons, baseline reproductions, build and
  test logs are under `build/review/lexical-cell/`. No commit or push.

## Staged indexed-array commits across selections (2026-10-19, uncommitted)

- Diagnosed o8/42040 m42490: allocation op17 PC47 creates the private empty
  array; the selected string phi v17 is committed by op48 PC126
  `STOWNBYINDEX`, then the array is stored into an outer object and passed to
  the saved member call. The pinned interpreter uses own-property definition,
  not indexed Set. See [literal-initialization.md](literal-initialization.md).
- Added a prepaid indexed-commit table using the shared array cursor equation.
  Literal verification independently reconstructs each original stored use,
  definition order, Language domain, private identity and activation proof.
  Existing normal selection/aggregate coverage now admits certified array
  storage. Every staged indexed commit must acquire that independently checked
  complete native array projection; no indexed assignment fallback is allowed.
  Tree operands and existing original/recovery ports retain successful commits
  and exception exits. No printer change, new premise or shape-specific path.
- All three targets complete under --language-source: **o8/42040 m42490,
  o15/20252 m20697, o28/41167 m41622**. Under previous flags o8 and o28 complete;
  o15 retains metadata-level `ModuleEnclosureError::kContract` for lazy imports
  (no method/PC). Both 40-input cohorts versus **abf950a8** have no regressions
  and no text or position-map drift in any previously complete record:
  **528 -> 530/620** previous flags; **578 -> 581/620** --language-source.
  Only those two/three manifests change, respectively.
- New/refreshed tests **5/5**. The pinned es2abc fixture asserts its own indexed
  definitions and caller exception exits, then passes **234** original-source /
  engine-output Node scenarios: short-circuit/getter/throw order, receiver,
  callee replacement, descriptor flags, fresh identities and hostile inherited
  indexed setters. Replacing a literal definition with indexed Set is detected.
  Synthetic tests cover wrong-edge commits, early observation, cursor/domain/
  coverage/projection mutations, copies/register/block variants, fresh loop
  activations and unfinished re-entry. Exact byte/work limits pass at
  **200/201/400/800**; measured work/storage grow linearly.
- Full build passed; fixed source regression suite **65/65** serial. Required
  CLI/corpus/failure/receipt/manifest/ISA/call-spread/staged/literal/logical/array
  sweep **149/157**. Its eight failures are the previously documented
  `family_source_cli_test`, `literal_construct_test`, `mixed_literal_test`,
  `phased_literal_test`, `literal_closure_source_test`,
  `unguarded_literal_closure_source_test`, `derived_literal_receiver_source_test`
  and `unguarded_derived_literal_receiver_source_test`; none of their checks
  were weakened. All eight reproduce on the rebuilt **abf950a8** baseline at
  the same assertions (`baseline-failures.json` and per-test logs).
- All new .mjs outputs pass `node --check`. o15 is existing lazy-import ArkTS
  syntax: its body passes Node syntax checking with only `import lazy` adapted
  to `import`; pinned es2abc accepts the full lazy form after the documented
  string-export alias adaptation (`as "KeyMenu"` -> `as KeyMenu`). Neither is
  a claim about Node executing lazy imports. Peak reported CLI RSS is
  **42,549,248 bytes** (previous flags) / **40,517,632 bytes** (--language-source);
  even four simultaneous CLI peaks are below **171 MB**, plus the small driver.
  Evidence: `build/review/staged-indexed/`.

## Retained predicate snapshot with a private literal argument (2026-10-19, uncommitted)

- Diagnosed m27565 PC903: op302 PC812 is an already-materialized condition
  input. Its projected effect successor is the saved member op313 PC839,
  rather than branch319. The previous prefix proof correctly refused moving
  that call across the Reference and outer allocation, but had no way to keep
  its existing storage while composing the independently proved literal arms.
- Added a bounded prefix split only for original certified literal-arm phi
  occurrences seeded by unmet References. Every retained leading root needs
  a language snapshot and successful Commit availability at the condition;
  its order, temporary and original exception exit stay ordinary. The movable
  suffix retains the original order/catch checks. Independent selection and
  existing TreeFlow/recovery verification remain required. No printer change,
  allocation-exclusion removal, new premise or joint keep-edge admission.
- **o24/27331 completes**, including m27565 op337 PC903. Both 40-input cohorts
  versus **6514565c** change only that record: **527 -> 528/620** previous
  flags, **577 -> 578/620** --language-source. All previously complete text is
  byte-identical, with no status regression. Both new corpus outputs pass
  `node --check`.
- New pinned es2abc fixture exports three complete functions and passes
  **216** original-source/engine-output Node scenarios, including producer
  before the body's try/catch, once-only evaluation, callee/receiver identity,
  argument getters/throws and mutation after the snapshot. Synthetic variants
  and mutations pass, with exact byte/work boundaries at **200/201/400/800**
  for the arm, enclosing reference and independent selection verifiers.
- Full build passed; `ctest --preset source-regression -j 1` **65/65**;
  new tests **2/2**; targeted **13/14**, with only the documented
  `phased_literal_test` kArmSelection mutation at line707. Required sweep
  (including nested_literal/literal_arm/logical) **115/116**, with only the
  documented `family_source_cli_test` owner/origin-arena failure. No assertions
  or printer expectations were weakened.
  See [literal-event-view.md](literal-event-view.md); scratch diagnostics,
  baseline comparisons and test logs: `build/review/literal903/`.

## Nested literal selection in a member-call argument (2026-10-19, uncommitted)

- Extended the original LiteralEventView/arm proof to phased inputs, then added
  `LiteralReferenceView` for a selected field inside an enclosing verified
  private literal. Only unmet member References seed discovery. Original arm
  phi uses, definition/Commit identities, private ownership, effect order and
  catch correspondence are independently rederived before forest membership
  may replace ordinary phase equations. Ordinary allocation exclusion stays;
  no joint predicate/keep-edge admission, printer change, or new premise.
- o24/27331 m27565's saved `showToast` Reference (op107 PC305), enclosing object
  and selected `message` definition now compose into call op131 PC369. The
  record remains incomplete at **m27565 op337 PC903**, saved property op313:
  `FunctionTreeError::kExpression > ExpressionError::kCall >
  CallPlanError::kReference > CallReferenceError::kNotInline >
  EvaluationKind::kRoot > TemporaryReason::kCrossRegionValue`. This later
  obligation is parked; o7/28433 remains excluded.
- Full build passed. The two new tests pass; the real pinned es2abc fixture
  exports both functions as complete source and passes `node --check` plus
  **120** original-source/engine-output Node scenarios (selected getters and
  throws, catch, field order/descriptors, receiver and callee replacement).
  The synthetic phased test includes copy/block-split/register-renaming,
  wrong-arm/consumer, duplicate consumption, escaping inner value, reordered
  outer definitions, wrong catch and exact byte/work refusals. Both indexes
  pass **200/201/400/800** widths with measured linear growth; at 800 the arm
  index uses 1,104,989 charged bytes and the enclosing index 1,327,203 bytes.
- Final verification: full build, fixed source suite **65/65** serial, new
  tests **2/2**, targeted **11/12**. The targeted failure is the documented
  `phased_literal_test` kArmSelection mutation (`changed` at line707), also
  reproduced on the baseline test executable (line662). Required sweep
  **112/113**; its only failure is the documented `family_source_cli_test`
  owner/origin-arena failure. No assertions or printer spellings were changed.
  Verification logs and comparisons: `build/review/literal-nesting/`.
- Both 40-input cohorts versus **3168de42** retain **527/620** and **577/620**
  complete. No source, position map, or record metadata file changes; the only
  file change in each cohort is `o24/manifest.json`, solely the target's first
  refusal location PC369 -> PC903. No new corpus output needs `node --check`.

## Readable-output test expectation refresh (2026-10-19, uncommitted)

- Test-only follow-up: updated stale assignment/object/function/arrow/default
  grouping expectations and mutation selectors. The three requested tests
  (member chain, record imports, widget globals) pass. Found and repaired the
  same issue in Index, Content, window/breakpoint/card/tabbar/viewmodel records,
  module entry initialization, deferred captures and phased nested literals.
  Every repaired mutation still changes parseable source and is behaviorally
  detected; no production code or behavioral assertions were weakened.
- Conservative printed-token source scan selected **688 tests**, run with
  `-j 6`: initially **637 passed / 51 failed**. Final repaired/related batch
  **20/20**; fixed source suite **65/65** serial; logical/literal-arm **8/8**;
  required sweep **103/104**, only the documented `family_source_cli_test`.
- **37 broad-run failures remain** after the repaired batch: documented
  snapshot/literal/receiver/try/class/generator failures, a historical community
  ability worker failure, plus low-level failures independently reproduced
  using a fresh archive build of pre-grouping **d4076bd2** (register_uses,
  metadata_index, derived_cells, expression_precedence and decision_snapshots).
  The latter already has an invalid mutation before grouping; it was left
  unchanged. No claim is made that the community worker's empty error identifies
  a timeout. The ordinary community graph test passed.
- Full test lists, per-failure evidence and logs:
  `build/review/readable-tests/report.md`, `tests.txt`, `remaining-tests.txt`,
  `{selected,repaired,fixed,logical,sweep}.log`, and `baseline-*.log`.
  Worktree checkout was sandbox-blocked; a read-only git archive was used.
  Existing wtbase stays at **41c20e3c**. No commit, push or stash.

## Conditional literal arm integration (2026-10-19, uncommitted)

- Baseline `41c20e3c`. The exact m65897 ValueIR shows **normal**, not phased,
  flow: op8/v25 is the saved `Image.create` read, refused because it crosses the
  argument selection before op27/PC64. The allocation is already a verified
  phi-input literal. See [literal-event-view.md](literal-event-view.md) for the
  ValueIds/UseIds/PCs and the original `MemberReferenceInline` failure.
- Added `LiteralArmIndex` over the accepted LiteralEventView: original entry/phi
  edges, unique external observation, committed final value, dominated all-path
  forest coverage, acyclic single execution and original exception exits.
  Shared prepaid indexes and memoized disjoint arm walks retain O((V+E) log V).
  The verifier reconstructs independently. Only an unmet member Reference seeds
  the new normal selection path; the existing order/receiver/evaluation/tree/
  recovery proofs remain authoritative. Phased allocation exclusion unchanged;
  no joint predicate/keep-edge admission, new premise or printer changes.
- **o24/63384 now completes**, including m65897 and the sibling fallback in the
  same record. Both 40-input cohorts: **527/620 previous flags**, **577/620
  language-source**, up one each. All 526/576 previously complete outputs are
  byte-identical; only record o24/63384's manifest entry changes (3 -> 0).
  Both new outputs pass `node --check`. No other target was pursued.
- Full build passed; fixed `ctest --preset source-regression -j 1`: **65/65**.
  New tests **3/3** (event view, arm view, real es2abc/Node fixture), including
  200/201/400/800 widths, exact byte/work budgets and arm/value/exit/catch/order/
  consumption mutations. Fixture was incomplete at baseline (method480 PC69,
  `kNotInline > kRoot > kCrossRegionValue`); now complete, with **140 Node
  differential scenarios** against original source and compiler/hash metadata.
- Required sweep **103/104**: pre-existing `family_source_cli_test` owner/origin
  arena failure. Broader logical target selection **3/5**: `logical_regions_test`
  and its Node wrapper fail the same stale `value.items(({probe:` formatting
  assertion, independently reproduced in baseline 41c20e3c (old line1170).
  These expectations were not weakened or changed in this slice.
- Evidence: `build/review/literal-integration/{full-build,fixed,new-tests,
  targeted,sweep}.log`, `comparison.json`, `value-ir.txt`, fixture baseline and
  cohort logs. Native process RSS measurement via `/usr/bin/time -l` was blocked
  by the sandbox's `sysctl kern.clockrate`; no new RSS claim is made.
  Staged/multiblock initializer discovery and phased-arm composition remain
  separate work; o24/27331 and excluded o7/28433 remain unchanged.

## Conditional literal event view: partial foundation (2026-10-19, uncommitted)

- Baseline `41c20e3c`. Added an **unhooked event census**, not completed
  conditional selection composition. `LiteralEventView` retains original
  allocation/definition/nested operand identities, consumers, Commit phases
  and exception exits; its verifier recomputes the census from the original
  graph and independently verified LiteralPlan. Explicit-stack forest indexing
  is linear and uses prepaid TreeCheckBudget storage.
- The allocation exclusion, selection admission, member-reference checks and
  all production placements remain unchanged. **m65897 is not complete**:
  o24/63384 still has `kNotInline > kRoot > kCrossRegionValue` at PC64;
  o24/27331 m27565 still has the same chain at PC369. o7/28433 was not touched.
  Conditional arm coverage, selection/composition integration, independent
  TreeFlow/recovery consumption and the real es2abc/Node fixture are outstanding.
  See [literal-event-view.md](literal-event-view.md); this is below the requested
  m65897 acceptance boundary and must not be counted as completion.
- Full build passed. New `literal_event_view_test` passed (existing bytecode/SSA
  fixtures, nested/empty-array/exception cases, mutations, 200/201/400/800 and
  exact byte/work budgets). Fixed source suite **65/65**. Targeted tests **2/3**:
  `phased_literal_test` fails its existing `kArmSelection` mutation's `changed`
  assertion, reproduced using the baseline test executable (old line662,
  new line707). Required sweep **103/104**: the previously documented
  `family_source_cli_test` owner/origin-arena failure remains unchanged.
- Regenerated both OLD and NEW 40-input cohorts: **526/576 complete** unchanged;
  every manifest and every emitted source file byte-identical, not merely the
  previously complete subset. No new complete output requires node --check.
  Evidence: `build/review/literal-event-view/{build,fixed,targeted,sweep}.log`
  and `comparison.json`. No new engine-output Node differential is claimed.

## Readable grouping slice 1c: residual contexts (2026-10-19, uncommitted)

- Baseline `6bdd4ae9`. Test-only syntax census covers every emitted JS/ArkTS
  grouping pair, queries production grouping decisions, and retains `kUnknown`
  for unmapped contexts. Source census **5,861 -> 3,985**; previous flags
  **4,991 -> 3,354**. Occurrences/top-15/examples are under
  `build/review/paren1c/`; see [readable-grouping.md](readable-grouping.md).
- Bare `void 0` is limited to explicit Expression/AssignmentValue positions;
  parameter cursors now supply the latter. Synthetic name-preserving object
  selections omit their envelope only in already-proven ungrouped positions,
  without self-binding IIFEs. Computed keys, selection, names, scopes, `(0, ...)`
  and all brace rules are unchanged. Unknown/operator/postfix contexts stay
  conservative; all 188 assignment/member-base groups remain.
- Complete sets/statuses **526/576/80** unchanged. Strict es2abc/disasm at both
  default and O0: **526/0/0**, **567/0/9**, **80/0/0**
  (pass/differ/unverified), no allowance. Complete-JS token removals:
  **1,624 / 1,786 / 220**; token checks **526/0/0**, **563/0/13**, **80/0/0**.
  All-JS Node checks including partial outputs **527/564/80**, zero failures.
- Full build passed; fixed suite **65/65**; grouping/brace **10/10**;
  required sweep **101/102**, only pre-existing `family_source_cli_test`.
  ProgressBar's mutation selector and the native-name wrapper-presence selector
  follow new spellings; behavioral/name assertions are unchanged. Tests include
  200/201/400/800 widths/depths and exact budgets. No commit/push/stash.

## Readable grouping slice 3: braces (2026-10-19, uncommitted)

- Baseline `edc9821e`. A prepaid `BracePlan` in `SourceVariables` uses original
  scope/symbol/target facts plus final binding/nullish/loop print projections.
  Sole-if alternate wrappers become `else if`; empty-scope, unlabelled bare
  statement-list blocks can flatten. Required bodies, lexical/function/class
  declarations, captured/catch scopes, labels, directive-sensitive strings and
  projected content stay braced. Child spans/textless anchors use the same
  counting/real token actions. No expression or value-call policy change.
- A constructed binding differential caught projected lexical declarations
  (`BindingInitializers::statements`) absent from the original scope census.
  The eligibility check now keeps those blocks; the unchanged behavioral
  oracle and a focused plan regression validate this boundary.
- Complete sets/statuses unchanged: **526/620**, **576/620**, paired **80/80**.
  Previous flags remove **96** else wrappers; language-source removes **106**;
  paired removes none. No real cohort bare block qualifies; the standalone
  tree/Node tests exercise flattening and completion preservation.
- Strict es2abc/ark_disasm, both default and O0 (no allowance): previous flags
  **526 pass / 0 differ / 0 unverified**; source **567 / 0 / 9**; paired
  **80 / 0 / 0**. Nine unchanged compiler failures remain unverified. Token
  checks: **526/0/0**, **563/0/13**, **80/0/0** (pass/fail/unverified); the 13
  ArkTS files are unchanged. All-JS Node syntax: **527/564/80**, zero failures.
- Full build passed; fixed `source-regression -j 1` **65/65**, brace/grouping
  **9/9**, required sweep **98/99**. Only the documented pre-existing
  `family_source_cli_test` owner/origin-arena failure remains in the sweep.
  Exact byte/work and width/depth cases cover
  **200/201/400/800**. See [readable-grouping.md](readable-grouping.md) for rules,
  ten examples and compiler hashes. Reports/logs:
  `build/review/braces/{finalcheck,finalchecks,checkpair,final-output-check.json}`.
  The corrected executable's sources are byte-identical to the compiler-checked
  outputs. No commit, push or stash.

## Activation-local staged literals (2026-10-19, uncommitted)

- Baseline: `66ed407c`. `VerifyStaged` retains the existing DAG path unchanged.
  Only cyclic methods use the new shared full-flow dominator/DFS-feedback index.
  Allocation and successful definition commits form a dominance-ordered chain;
  unfinished-region feedback and definition re-entry refuse. Exiting an
  allocation-dominated region may abandon an unobservable object, but cannot
  return to its definitions without a fresh allocation. Original exception
  edges, no-escape uses, successful-commit availability and tree/recovery checks
  remain binding. No symbols, names or publication layout are changed.
- The fallback uses linear prepaid storage/indexing plus the existing dominator
  bound O((V+E) log V), with constant-time interval queries per construction;
  there is no per-literal CFG scan. Build and verification independently
  recompute the input proof. No new source-language premise.
- Target outcomes under V5: o5/28303 m28799 passes staged acyclicity and reaches
  `FunctionTreeError::kBinding > TreeObligation::kBindings` (no owned PC).
  o24/37520 passes that obligation in m38333 and reaches m38116
  `FunctionTreeError::kControl > TreeObligation::kDecisionPrefix`,
  `DecisionPrefixError::kPhaseUnit`, control1396 / synthetic Try8 (no PC).
  Neither record completes; downstream obligations were not changed.
- Both 40-input comparisons against retained `66ed407c`-equivalent outputs:
  **526/620** previous flags and **576/620** V5, zero status regressions and zero
  complete-record text/extension drift. Diagnostic changes are only o24/37520
  under previous flags and o5/28303 plus o24/37520 under V5. Maximum CLI RSS:
  **39,485,440** / **39,452,672** bytes respectively.
- Full build passed (`cmake --build build/regression -j 6 -- -k`). Serial fixed
  preset **65/65**; staged/literal targeted **6/6**, including the two new tests
  (**2/2** on the final fixtures). The serial CLI/corpus/failure/receipt/manifest/
  ISA/call-spread sweep is **89/90**; only the previously documented
  `family_source_cli_test` fails. `evaluation_input_cli_test` and
  `tree_failure_cli_test` now assert the actual next leaves above, preserving
  CLI/manifest equality and real synthetic/absent-location evidence.
- Real es2abc fixtures and engine-output Node differential cover conditional
  initialization inside loops, surrounding/nested loops, fresh identities,
  property order, zero iterations and throws after an earlier field commit.
  The unfinished catch-cycle fixture stays a typed negative. Unit mutations
  reject unfinished re-entry, repeated definitions without reallocation and
  partial-object observation; 200/201/400/800 and exact byte/work budgets pass.
  Emitted positive fixture output passes `node --check`; no new cohort output
  was published. Compiler/source/ABC hashes and commands are in the fixture.
- The existing ISA generator refreshed the checked-in report: **417 ABCs /
  1,309,699 instructions**, no probe failures; **145 SupportedUnverified /
  159 Unmeasured / 28 NonExecutable**. The historical APPLY unsupported rows
  are gone. The remaining raw unsupported first refusal is Sendable creation
  under previous flags; none under V5. JSON stays untracked under
  `build/review/triage/staged-accepted-isa/`. This is refreshed measurement of
  prior APPLY support, not new ISA semantics or a SupportedVerified claim.
- Acceptance logs, per-record comparisons and scratch diagnostics are under
  `build/review/triage/staged-accepted-*`. Temporary instrumentation was removed.

## Nested APPLY snapshot accounting — uncommitted follow-up to 8922134a

- Evidence: o7/17736 m18306 op138 PC379 has the correct result consumer Use160
  in op141 PC387 (`indexOf`). Its own inputs are Use153 -> op125 PC345 (saved
  `Math.min`), Use154 -> op122 PC337 (`Math` receiver), and Use155 -> op127 PC351
  (private argument array). The refusal is actually VerifyPredicateSnapshots'
  interval-end check, not a consumer mismatch: child interval ends at 7 while
  serial is 8. The extra event is op134 PC369, the private array length read,
  already proved/classified kArrayCursor. The witness reports the current APPLY
  op and its valid consumer; it does not identify a different expected owner.
- Local fix: the shared snapshot Events function treats independently proved
  kArrayCursor bookkeeping like other projected initializer events. No ownership,
  interval, order or exception condition was removed. ArrayInitialization and
  evaluation verification still independently reject forged cursor classification.
  No new allocation/index or asymptotic work is added.
- Real es2abc fixtures add `a.indexOf(f(...xs))` with a reused predicate result
  and `g(h(...xs), y)`. Engine-output Node comparisons check calls, getters,
  iterator order, receiver identity and child throws; adapted es2abc round-trip
  checks continue to pass (the documented export-syntax adaptation is unchanged).
  `g(...h(...xs))` is a separate negative fixture retaining the existing
  ArrayInitializationError::kSharedOperand boundary, not a newly admitted protocol.
- Baseline comparison against retained 8922134a outputs: previous flags
  **526/620**, source **576/620** (575 before). The sole status/diagnostic change
  is o7/17736 becoming complete under V5; no complete-record text or extension
  drift. Its new output passes node --check. All 40 inputs completed in each run;
  measured V5 CLI peak RSS maximum **39,534,592 bytes**.
- Acceptance: full build passed; fixed preset serial **65/65**; call-spread
  **3/3**; combined targeted run **5/5**; CLI/corpus/failure/receipt/manifest/ISA
  sweep **86/87**, only the previously registered family_source_cli_test
  owner/origin-arena failure. All diagnostic instrumentation was removed.

## Narrow APPLY call spread — V5 (2026-10-19)

- V5 adds the separately approved `CallSpread()==kPrivateArgumentsV1`; V1–V4
  retain their meanings. Raw APPLY carries an argument-array form, including
  receiver, ordered effects, exceptional completion and normal result commit.
  Existing private array construction, cursor, callee/reference and tree/recovery
  proofs gate publication; the legacy fixed-argument matchers exclude APPLY.
- Both cohort runs compared against the retained ISA-3 recovery baseline:
  previous flags **526/620**, V5 **575/620** (was 573). No complete-record status
  regression or source/extension drift. Only the three target diagnostic chains
  changed (old flags now give typed kPremise); V5 newly completes o31/10300 and
  o31/28731. m29198 PC100 and PC154 both print native spread calls.
- o7/17736 remains incomplete: m18306 op138 original/working PC379,
  EvaluationError::kOwnership > kOperandOwnership, actual consumer Use160,
  actual owner op141 PC387 (the surrounding indexOf call). No ownership check
  was weakened. Normal block-split private constructions also retain typed
  CallSpreadError::kOrder at the existing scheduler boundary.
- Full build passed. Stable `ctest --preset source-regression -j 1`: **65/65**;
  new tests **3/3**; targeted tests **8/8**; CLI/corpus/failure/receipt/manifest/ISA
  sweep **86/87**, only the recorded family_source_cli_test owner/origin failure.
  The constructed APPLY lift expectation was refreshed from the production
  probe; it now lifts instead of claiming unsupported. Earlier fixed-suite
  failures caused by relinking producer binaries during execution were discarded;
  the stable rerun passed without changing those tests.
- Serial V5 cohort CLI reports: all 40 ABCs measured; maximum process peak RSS
  **39,419,904 bytes** (o4), below the 1 GB cap.
- Node differential passes the real engine-exported fixture (five functions,
  six APPLY sites), including order, throws, receiver/callee rewrite, sparse,
  empty and string inputs. New corpus outputs pass node --check. The pinned
  es2abc recompile preserves per-method createarray/STARRAYSPREAD/APPLY sequences
  after an identifier-export syntax adaptation. Unmodified full-file recompile
  fails on the existing string-named export aliases; this is not a fully passing
  unmodified round-trip. See the fixture README for commands and SHA-256.
- The modified Array.prototype iterator difference is explicitly demonstrated
  as the approved V5 difference, not counted as an Ark execution pass. No Ark VM
  run is claimed. The requested matrix is not exhaustive: cross-block publication
  and full exception-edge mutation coverage remain review/follow-up boundaries.

## 更新规则

- 每次提交连贯改动后更新本页：交付内容、构建与验证证据、剩余门槛。历史记录写入 `history/`。
- 不按文件数、提交数或 complete 数量宣布完成；通用性以冻结留出集为准，见
  [审计共识](2026-10-12-audit-consensus.md) §5。
- 全语料批跑、RSS 基准和全套测试仍按用户要求暂停；固定 65 项和定向验证可以运行。

## ISA increment 3：current Unmeasured 指令证据

- 基线 `7d97d2a6`；按用户允许的边界完成 **127 个 current** 变体的证据表，
  **47 个 deprecated 留待后续**，未推定它们不能执行。完整逐变体 handler/编译器
  引用、O0/default 实测、raw lift 和语料影响见
  [current ISA evidence](isa-current-evidence.md) 与 `tests/isa/current_variants.json`。
- 125 个 C++ handler 已实现，NOP 为显式 no-op；LDNEWTARGET 在 C++ interpreter
  FATAL、assembly 路径 stub，但 baseline/AOT 有实现。因此 **没有新增 NonExecutable**
  拒绝，也没有生产语义/准入改动。仅修复 test-only coverage_probe 对 prefixed
  secondary-opcode 0 的 prefix 报告（按真实 decoded size/operand widths 计算）。
- 127 个 constructed ABC 全部 engine + SDK ark_disasm 交叉解码，raw lift
  **43 ok / 84 UnsupportedInstruction**；builder 新增预先计费的空 tagged literal
  pool/index，保留旧默认序列化。它们不是可执行协议样本，不计 Node/Ark oracle。
- 24 种源码/模式、**48 次 es2abc O0/default** 编译与重新编译 hash 对比通过；
  **82 个变体 observed，45 个 not observed**。后者不是 impossible；patch 的
  additional-var/symbol-table 工作流仍是 emitter probe 缺口。编译器、命令和所有
  hash 见 [fixture README](../../../tests/fixtures/isa/current/README.md) / manifest。
- 完整构建通过；固定集 **65/65**；新测试的三组检查通过（全量 cross-decode/lift、
  48 命令重编译、200/201/400/800 与精确 builder budget）。最终 sweep **86/87**，
  唯一 `family_source_cli_test` 为既有 owner/origin arena 失败，未弱化断言。
- ledger **413 ABC / 1,309,154 指令**，无 probe failure：**144 SupportedUnverified /
  160 Unmeasured / 28 NonExecutable**；14 项提升来自新增 complete-fixture 证据，
  不是新增实现。oracle columns 仍为空，不能把重新编译输入当作 decompile round-trip。
- 两种探索集逐字相同（包括 manifest/partial）：旧 flags **526/620**、V4
  **573/620**；3,635 / 3,776 文件无差异。报告 `/private/tmp/isa3-cohort-comparison.json`。
  未 commit/push。下一步优先 APPLY 私有参数数组联合证明（3 个 first-refusal record），
  再补原有 primitive/width 的语义 oracle，随后 this/super/对象协议；复杂 async/
  generator 和 patch/frame track 分开。无额外 premise 授权被假定。

## ISA increment 2c：常量字符串键的原生 name-setting

- 基线 `67083c01`。仅对 STOWNBYNAMEWITHNAMESET 两种宽度解除已证明的 private
  literal 门：新建且唯一消费的匿名 function/arrow/class、pool key 身份、构造区间
  内效果/异常顺序及不逃逸均复验。DataProperty 保留 name-setting 属性；独立
  tree operands / family enclosure / structure 检查身份与匿名性，打印保持匿名，
  使用原生 NamedEvaluation，不生成显式函数名或普通赋值。
- class RHS 复用原 class/prototype/Hole 证明及同一 expression lowering；只对新
  naming obligation 种下该证明，不重排已有 literal。带 static initializer 的
  class、共享/已命名的值、非 private/staged store 和 computed-key stores 继续拒绝。
  computed numeric-key `.name` 差异没有获得新前提，也未开放。
- 完整构建通过；固定集 **65/65**；7 项定向测试 **8/8**。新增 literal proof/
  mutation、200/201/400/800 与精确 byte/work 边界、真实 es2abc 两宽度 fixture，
  两种契约的 engine-output Node 差分（name/descriptor、prototype setter、sibling
  getter 顺序及异常）通过。node --check 通过，编译器命令/hash 已登记。
- `cli|corpus|failure|_receipt|manifest|isa` sweep **85/86**；唯一失败
  `family_source_cli_test`（node escaped its owner or origin arena）与
  `/private/tmp/isa2b-sweep.log` 的基线失败相同；未修改既有断言。
- 全 ledger 238 ABC / 942,564 指令：**130 SupportedUnverified / 174 Unmeasured /
  28 NonExecutable**。named 两宽度仅在实际有 complete fixture 的 profile 6
  提升；computed 两宽度仍 Unmeasured。Node 证据独立记录，不伪造 occurrence oracle。
- 两种探索集所有文件（含 manifest/partial）逐字相同：旧 flags **526/620**，
  V4 **573/620**；3,635 / 3,776 文件无差异。既有 paired/fixture 记录也无状态
  变化，仅新增 named_properties fixture 完成。比较记录：
  `/private/tmp/isa2c-cohort-comparison.json`；ledger `/private/tmp/isa2c-coverage`。
- 参见 [语义与证明边界](isa-properties-runtime-evidence.md) 和
  [fixture README](../../../tests/fixtures/isa/named_properties/README.md)。未 commit/push。

## ISA increment 2b：原始 name-setting 语义（未完成源码恢复）

- 基线 `163b91aa`；四个 WITHNAMESET 变体增加类型化 `PropertyNameSetting`，复用
  own definition，保留 acc、descriptor/name mutation 的可抛出效果与 Value IR 身份。
  接收者字段捷径不丢弃该属性；evaluation builder/verifier 以有位置的
  `LiteralError::kNameSettingProof` 拒绝尚未证明的源码投影。
- **本轮请求尚未完成**：computed object-key 事件、fresh anonymous function/arrow/class
  的 property-driven naming、独立 tree/family/recovery 证明和 engine-output Node
  差分仍缺失。没有将 raw lifting 或拒绝门当作源码支持。numeric computed key 的
  pinned fast-path `.name` 差异已记录在 [runtime evidence](isa-properties-runtime-evidence.md)。
- 完整构建通过；固定集 **65/65**；name_setting / evaluation_input / property evidence /
  constructed branches / coverage matrix **5/5**。新测试覆盖所有四个格式、操作数变异、
  独立 import verifier 拒绝删除 naming 属性、200/201/400/800 和精确 byte/work 边界。
- 指定 CLI/corpus/failure/receipt/manifest/ISA sweep **85/86**；唯一失败为已登记的
  `family_source_cli_test`：`node escaped its owner or origin arena`，与基线相同。
- 台账重跑 237 ABC / 941,774 occurrences，分类无变化（128 SupportedUnverified、
  176 Unmeasured、28 NonExecutable）。两个探索 flag 集与保存的证据基线逐文件
  byte-identical（3,635 / 3,776，含 manifests）；526/620、573/620 无状态变化。
- 构建与测试日志：`/private/tmp/isa2b-full-build-final.log`、`isa2b-fixed.log`、
  `isa2b-targeted-final.log`、`isa2b-sweep.log`；台账 `/private/tmp/isa2b-coverage`。
  未 commit/push/stash；用户输入 ABC 未修改。

## ISA increment 2：属性变体证据切片（未完成实现）

- 基线 `5e057b6f`；**没有生产代码改动，没有新增属性指令 lifting 或源码支持**。
  [逐变体证据](isa-properties-runtime-evidence.md) 确认 21 个 handler 全部实现；
  不能沿用上一轮 NonExecutable 分类。真实 O0/default 编译均覆盖 6 个 super
  变体和 4 个 name-setting 变体；8 个 frame-this 与 3 个 indexed store 在探针中
  未出现（不宣称穷尽不可生成）。21 个独立构造 ABC 加两个编译 ABC 均通过双 decoder。
- 发现 indexed Set 的 numeric Proxy key 与源码 string key 差异；frame-this 不能
  换成可写 ABI 寄存器；name-setting 是 define 后的第二个有序 heap effect；computed
  super/write 需要扩展原有 home-object/receiver/coercion 对应证明。尚未实现这些证明，
  没有假定新 premise，也没有把普通写入/定义互换。engine-output Node、语义变异和
  新 lifting 的预算测试仍未完成。
- `isa_property_evidence_test` 含 3 组：全部编码/handler 证据、hash/重编译/SDK 与
  engine decode/current refusal、200/201/400/800 和精确 builder budget。注册表生成器
  保留其他 family 的 fixture。覆盖台账 237 ABC / 941,774 occurrences / 189 observed
  variants，分类仍为 128 SupportedUnverified / 176 Unmeasured / 28 NonExecutable。
- 完整构建通过；固定集串行 **65/65**；property evidence / constructed branches /
  coverage matrix **3/3**；指定 CLI/corpus/failure/receipt/manifest/ISA sweep **85/86**，
  唯一失败为既有 `family_source_cli_test`：`node escaped its owner or origin arena`。
- `/private/tmp/isa2-coverage` 与保存的 `/private/tmp/isa1b-coverage-final` 逐文件比较：
  old flags 3,635 文件、V4 3,776 文件，含 manifest **全部 byte-identical**；526/620、
  573/620 不变。比较回执 `/private/tmp/isa2-cohort-compare.json`。未 commit/push/stash。

## ISA increment 1b：构造 ABC 与不可执行分支拒绝（待 cc 审查）

- 基线 `845c786a`。新增 `SemanticError::kNonExecutableInstruction`（7，原值不变），
  用固定大小的 opcode / `RuntimeEvidence::kPinnedExtendedBranches`（0）见证保留
  28 个扩展分支的 pinned-runtime 拒绝。有效分支不再错误折叠为 malformed；
  未解析目标仍是 malformed。JEQZ/JNEZ 及资源分类未变。见证贯通 raw probe、
  `abc_semantic`、route receipt 和 record-entry JSON，并校验反序列化。
- 测试专用两遍 writer 在 `tests/support/abc/builder.py`：单一 12.0.6 ECMAScript
  module/method、ASCII 字符串池、类型化实体/标签、相对跳转、catch-all、region/index、
  Adler-32；预先计费，checked uint/ULEB/branch/label，最大 128 MiB，不供生产调用。
  28 个独立拒绝 ABC 经 engine decoder 和 SDK ark_disasm 交叉验证。两个
  JEQZ/JNEZ 控制 ABC 与 es2abc 等价源码均由引擎导出，再作 Node getter/异常轨迹差分。
  不执行这 28 个不可执行指令，不将 disassembly 或拒绝称作语义支持。
- [覆盖台账](isa-coverage.md)：214 ABC / 934,957 occurrences，167 个变体出现，
  28 NonExecutable、128 SupportedUnverified、176 Unmeasured，其余三类为 0。
  NonExecutable 必须有被 hash 固定的引用、构造文件、raw/record 拒绝和通过的测试；
  只给实测 profile 分类。JSON 生成物在 `build/isa-coverage/coverage.json`。
- 完整构建 `cmake --build build/regression -j 6 -- -k` 通过；固定串行 **65/65**；
  定向 non_executable / constructed branches / coverage matrix / branch condition /
  record_failure_json / source_route **6/6**。构造 suite 内含 5 组测试，覆盖
  200/201/400/800 和精确预算、错误标签/范围/编码字段、JSON 变异、citation/hash 变异。
- CLI/corpus/failure/receipt/manifest/isa 扫描 **84/85**，唯一失败是既有
  `family_source_cli_test`（node escaped its owner or origin arena）。修复了
  `isa_pin_test` 的测试准备：继承父配置选定的 Ruby 3.2.3，复制缺失的 access/ISA
  catalog 模板；pin/mutation 断言没有放宽，现通过。
- 最终扫描 `/private/tmp/isa1b-coverage-final` 对已保存的 increment-0 输出
  `/private/tmp/isa-coverage-full`：旧 flags 3,635 文件、V4 3,776 文件（含 manifests）
  全部逐字节相同，**526/620、573/620**，0 状态变化、0 文本变化。
  对比回执 `/tmp/isa1b-cohort-compare.json`；cc 仍可独立对当前基线复验。
- 日志：`/tmp/isa1b-build-acceptance.log`、`/tmp/isa1b-fixed.log`、
  `/tmp/isa1b-targeted-final.log`、`/tmp/isa1b-sweep-acceptance.log`。
  未 commit/push/stash；用户的 `sample.tar.gz` 和 `tests/samples/big.abc` 未改动。

## Round 76：静态初始化器 self-binding（证据阶段停止，待 cc 审查）

- 基线 `a19178ed`。仅新增[证据记录](round-76-static-self.md)，没有修改生产代码或测试，
  没有放宽 guard、capture、静态初始化时序、命名或准入；未 commit/push/stash。
- 实际 ABC 顺序与任务中的待核实假设不同：o0/4660 creator m4850 为
  class13 → inner self-store28 → initializer m5040 创建40/调用51；o20/8166 creator
  m8392 为 class39 → inner self-store54 → m8556 创建250/调用261。外层发布均在之后。
  FindClassSelfStores 证明私有 parent 区间与支配；conditional 读取探针将 self Guarded
  义务重绑定为已初始化 local，均不需要 deferred。m8556 还捕获两个普通外层函数。
- 现有 ClassSelfOrder 仍要求空 captures 和 ClosedClassFields；两目标 conditional
  探针分别在 kOwner/kUnsupported 拒绝。initializer tree 用 IncomingCells::kReject，
  static-field destination 禁止 capture/self。现有 class naming 防遮蔽原绑定，不能将
  cell 重绑定为 native inner name。需要内层名字/外层 cell、重入、所有写入及静态
  初始化事件的跨层对应证明，按本轮明确停止规则未擅自实现。无新前提申请。
- 两个首因不变：SemanticProofError::kInternalValue > InternalValueReason=6，
  m5040@12、m8556@13。完整构建通过；固定集串行 **65/65**；class/self/initializer/
  capture 定向 **14/15**，仅已登记的 unguarded_captured_receiver_source_test 失败；
  CLI/corpus/failure/receipt/manifest 扫描 **72/73**，仅已登记的 family_source_cli_test。
- 重跑两组探索对 explore75/explore75s：旧 flags **521/620**、source **567/620**；
  **0 manifest 变化、0 状态变化、0 完整或不完整源码/扩展名漂移**。无新 complete，
  新输出 Node 检查不适用。没有实施新投影，未把临时 probe 当作 Node 差分或规模验收。
- 原始指令、probe、构建/测试日志和逐记录比较在 `/private/tmp/abcd-round76/`。
  未跑全套测试、留出集或 RSS 基准；独立只读复核支持停止结论，仍待 cc 审查。

## ISA 覆盖增量 0：实测台账（待 cc 审查）

- 生产代码未改；复用现有 `LiftSemanticInstruction`，逐指令测量不在首个拒绝后停止。
  test-only probe、流式 JSONL 汇总、空 oracle registry 和一致性测试已加入；详见
  [332 变体矩阵](isa-coverage.md)及[机器数据](../../../tests/isa/coverage.json)。
- 扫描 40 个探索 ABC（620 module records）、5 个配对 ABC、137 个 tests fixture，
  共 934,840 条指令、139 个实际出现的变体。128 个 SupportedUnverified，
  204 个 Unmeasured；未导入指令级 oracle，SupportedVerified 为 0。
- V4 三个 unsupported 首拒绝均实际解码为 APPLY：o7/17736 m18306@379、
  o31/10300 m10718@56、o31/28731 m29198@100。旧 flags 另有 SendableTest 的契约差异。
- 完整构建通过；新增测试加 catalog 3/3；固定集串行 65/65；指定 sweep 78/79，
  唯一失败为已登记的 family_source_cli_test（owner/origin arena）。没有更新旧测试期望。
- 探索输出对现存 Round83 after-old/after-source 比较：3,635 / 3,776 个文件
  （包括 manifest）逐字节相同，无缺失；仍为 526/620、573/620。
  原始及关联 JSONL、生产回执在 `/private/tmp/isa-coverage-full/`；构建/测试日志为
  `/tmp/isa-{full-build-final,new-tests-final,fixed,sweep}.log`。未 commit/push/stash。

## ISA 覆盖增量 0：实测台账（cc 审查通过）

- 用户目标（2026-10-19）：覆盖 isa.yaml 全部指令的反编译，以构造样本或用例验证。设计获批：profile+变体为键的矩阵、逐 occurrence 证据、经生产 lifter 逐指令测量、方法完成不等于逐指令语义验证、oracle 分层、拒绝不算支持、deprecated 不推定不可执行、六类分类含 Unmeasured。增量 0：`tests/support/isa/coverage_probe.cc`（直接调用现有 LiftSemanticInstruction，无生产改动）、`tests/isa/coverage_matrix.py`、`isa_coverage_test`。扫描 182 个 ABC、934,840 条指令：332 个变体中 139 个有 occurrence；128 个 SupportedUnverified、204 个 Unmeasured，其余各类为 0；47 个 deprecated 均未出现。V4 当前三条 unsupported 首拒绝全部是 APPLY_IMM8_V8_V8。矩阵见 isa-coverage.md（完整 JSON 为生成物，放在不纳入版本控制的 build/isa-coverage/）。
- cc 独立审查（基线 c112ecae）：构建通过；固定集串行 65/65；两组输出逐字节相同（526/620、573/620）；isa_coverage/isa_catalog 测试通过。`isa_pin_test` 失败原因是嵌套 cmake 配置找不到 pinned Ruby（未传 Ruby_EXECUTABLE），属既有环境问题，与本轮无关。

## Round 83：DeepTypeUtils m39263 的定位诊断（cc 审查通过）

- 拒绝定位为 `EvaluationError::kOwnership > kProtocolContext > kMissingInput`（op60、PC145、Value49）：方法同时含 for-in 与 for-of，for-in 分支重验证 evaluation 时没有传入 ForOfEvaluationInput。临时补齐后又暴露 for-in emission view 仍假定透明 handler 有物理 try，以及 for-in acquisition 的重抛 handler（op11/12/13）被 ForInStmt 与 ForOfStmt 重复认领；需要统一透明转发入口的协议所有者，跨 evaluation、树与 recovery，本轮只交付诊断与拒绝证据测试。
- cc 独立审查（基线 66118ddf）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 输出逐字节相同；`--language-source` 只有 o32 的诊断变化；526/620、573/620 不变。

## Round 82：ProtocolOwned 投影下的 phased selection 绑定（cc 审查通过）

- m39073 op85/PC209 的 kPrefixArms 是 round 63 已支持的 phased retained selection（`typeof key === "symbol" || !new RegExp(...).test(key)` 的布尔物化），但 ProtocolOwned 投影压缩了控制节点，FindPhasedSelections 把控制块当成原始 phase 块而丢失了已证明的选择。现在选择绑定显式使用 ExceptionControl 的 PhaseControlUnit 映射（header、arms、join、condition paths），TreeFlow 独立重建；没有新增准入。DeepTypeUtils 推进到 m39263 的 `kSemantics > EvaluationError::kOwnership > kPlan`。
- cc 独立审查（基线 31687603）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 输出逐字节相同；`--language-source` 只有 o32 的 DeepTypeUtils 首拒绝变化；526/620、573/620 不变；扫描只有既有失败（family_source_cli_test、decision_snapshots_source_test）。

## Round 81：透明转发 try 与 for-of 协议控制共存（cc 审查通过）

- 复用 AnalyzeExceptionForwarding，新增类型化 `kForwardedTry`：逐入口证明相同 payload、相同最终目的地、路径终止且与 close 子图不重叠才接受；seal、topology、TreeFlow 与 recovery 分别复核；只有获证的 handler 不发射源码 try，其他普通 try 继续拒绝。结果：m23563、m23590、m39263、m60524 完整通过（record 仍被其他方法阻断）；m61486/m61706 转为嵌套 kNested；DeepTypeUtils 推进到 m39073 的 `kDecisionPrefix > kPrefixArms`（op85、PC209）。ComponentFactory 重编译输出的 m425 现在通过完整 ownership seal，证明此前是表示缺口。
- cc 独立审查（基线 1c12589b）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 输出逐字节相同；`--language-source` 只有 o32 记录 38853 的首拒绝变化；526/620、573/620 不变；扫描只有既有的 family_source_cli_test 失败。

## Round 80：for-of 全量诊断（cc 审查通过）

- 扫描 40 个输入、15,673 个方法，33 个含同步 acquisition 的方法、49 个 acquisition、12 个 record（for-of-round80.md）。分组：9 个 evaluation 已通过（record 被其他方法或后续分析阻断）、9 个 async 原始/规范化图对应、6 个“透明转发的普通 try 与协议控制共存”（含 DeepTypeUtils m39263 与 ComponentFactory 重编译输出：seal 与 topology 都拒绝任何未拥有的活跃普通 try，需把转发异常对应贯通 topology/TreeFlow/recovery）、3 个 close ownership、3 个输入值域、2 个嵌套 completion、1 个 driver 布局。没有可独立闭合的局部修复。
- cc 独立审查（基线 ce65e686）：构建通过；固定集串行 65/65；两组输出与基线逐字节相同（526/620、573/620）。

## Round 79 III：原生 for-of 首次发布（cc 审查通过）

- OriginalFlow/RecoveryFlow 加入 for-of 事件端口（acquire、cached-next read、next call、object check、done/value、成功边绑定提交、effectful close 端口，close outcome 保持 kind/payload/target 相关）；内部 iterator/next/result/close 值不获得源码变量或伪造 ExprId；初始联合验证通过才解除 kForOfRecovery，每次 recovery 投影重新验证。ComponentFactory（o20/6952）在 `--language-source` 下完成：`for ($key4 of this.tabsInfo.keys()) { $value1.push($key4); continue; }`；cc 对照原源码 `for (let keysElement of keys) { array.push(keysElement); }`：无闭包捕获循环变量，函数级 let 的赋值形式等价，尾部 continue 属可读性问题。新增 `for_of_source_cli_test`（引擎输出的 Node 差分）。重编译：小型 fixture 往返通过完整证明；ComponentFactory 实际输出重编译后 close 摘要义务通过，但完整 ProtocolOwnership seal 报 kOwnership（未扩展 B 的准入）。
- cc 独立审查（基线为 9269e30c 构建）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 输出逐字节相同（526/620）；`--language-source` 572 → **573/620**，唯一差异是 ComponentFactory 的新源码与 manifest；扫描只有既有的 family_source_cli_test 失败。

## Round 79 II-b：for-of 生产草稿与 TreeFlow（cc 审查通过）

- 投影 `ForOfEmissionView` 保留原 LoopId、header、成功/耗尽边与 completion 端口（不用透明转发）；生产 builder 在 acquisition 处生成未发布的 ForOfStmt 草稿，复用原声明与退出映射；TreeFlow 独立重建视图并检查 RHS、事件归属、success-only 绑定、耗尽边与 close 端口。m7171 的门禁由 kForOfCorrespondence 移到 `kForOfRecovery`（Op38、PC93）。显式 break/return 的新 fixture 在 close 证书处被 kRegionCoverage（TryId4、PC133）拒绝，保留为严格负例。
- cc 独立审查（会话重启后 scratchpad 被清空，审查工具迁到不纳入版本控制的 `build/review/`，以 a0b11c6a 构建基线二进制）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 两组输出逐字节相同，`--language-source` 只有 o20 记录 6952 的门禁变化（TreeObligation 16 → 17）；526/620、572/620 不变；扫描只有既有的 family_source_cli_test 失败。

## Round 79 II-a：ForOfStmt 语法、结构与打印（cc 审查通过）

- `ForOfStmt` 持有 iterable、原声明的赋值目标、body 与 label（per-iteration let 仍拒绝）；遍历、作用域/目标检查、嵌套 break/continue 标签；打印 `for (target of rhs) body`（逗号 RHS 加括号，`async` 目标加括号）；RecoveryFlow 仍明确拒绝该节点，生产 builder 不变，m7171 仍为 kForOfCorrespondence。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变。

## Round 79 增量 C（部分 4）：for-of 生产 evaluation 接线（cc 审查通过）

- PhasedBody 持有 sealed ownership 与匹配的 MethodBody，经借用 view 传入两条 phased 调用链的公共 evaluation 构造；在 temporary/phi 规划前接入 protocol disposition（内部值不成为符号或临时变量，成功边原始值提交作为绑定来源，body use 走普通规划）；独立 verifier 重算全部证据。tree 新增 `kForOfCorrespondence` 门禁。结果：m7171（ComponentFactory）到达树门禁；其余 3 个暴露原先被遮蔽的真实下一层：TimeUtils 为 literal staged acyclic，DeepTypeUtils 的另一方法 m39263 也有 for-of close（kMultipleExits），assertDeepEquals 的另一方法 m40670 为 control duplicate。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；扫描通过（只有既有的 family_source_cli_test 失败）。

## Round 79 增量 C（部分 3）：动态引用证明与 ForOfEvents（cc 审查通过）

- UseId 级动态引用证据：沿 SSA copy/phi 的原始入边回溯到 acquisition 或 cached-next 的正常 Commit，跨越新 acquisition 的旧定义拒绝；独立 verifier 反向重算。`ForOfEvents`：acquire、next-read/call、object-check、done-read/decision、value-read 的类型化事件表，保留 Before/Commit、原始节点、异常出口、成功边限定的原始值提交与 B 的 completion 端口。4 个目标 standalone 均通过；公共 EvaluationPlan 接线、内部值 disposition 与树门禁待续，生产叶子不变。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变。

## Round 79 增量 C（部分 2）：ForOfIterationProof（cc 审查通过）

- 在 B 的投影控制图上证明每轮恰好一次 advance、done/value 顺序、回边与 continue；key 提交保留真实 SSA 定义、存储身份与受影响 phi 的输入，值身份从本次 value-read 落地。4 个目标的 prover/verifier 均通过，生产首因不变。待续：callee/receiver 跨激活的动态身份、源码绑定/TDZ/live-out、完整事件表与公共 planner 接线。新 live-out fixture 在 B 处被严格拒绝（kLiveOut、kBodyDispatch）。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变。

## Round 79 增量 C（部分）：ForOfIdentityIndex（cc 审查通过）

- 类型化的 for-of 身份/成员/用法索引：复核 B 的控制对应，使用共享 SCC 身份与异常 CFG 支配关系，检查 iterator、cached next、advance result 的封闭使用及 ObjectCheck/done/value 顺序；明确不是 evaluation 准入证书。4 个目标的索引与重算一致，生产叶子不变（kProtocolEvaluationPending）。每轮 advance 次数、success-only 绑定、事件/端口对应与公共 evaluation 接线待续。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变。

## Round 79 增量 B：ProtocolOwned 控制拓扑投影（cc 审查通过）

- 只有整方法所有 close 义务独立通过才取得 `VerifiedProtocolRegionOwnership`（V4，确定性入口）；区域角色 OrdinaryTry/Inactive/ProtocolOwned；循环主体保留原始 phase 身份，close 子图以入口限定的 ProtocolCloseUnit 与 completion 端口表示；合成节点用 ProtocolClose 来源类型，不伪造 PC；VerifyExceptionControl 复验原始 close 证明、覆盖、端口、角色与边对应。4 个目标（m28799、m7171、m39073、m40502）越过 kMultipleExits，停在专用门禁 `kEvaluation > kProtocolOperand > kProtocolEvaluationPending`；m47128 整体走原路径。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；扫描 83/84，只有既有的 family_source_cli_test 失败。

## Round 79 A3i：body-protection 的角色拆分；close 证书在 4 个方法上完整成立（cc 审查通过）

- 按 Round 57 设计（循环骨架保留原控制身份）拆分 typed 证书：`kCloseCode`（内层 return-protection，检查成员覆盖）与 `kLoopBody`（外层 wrapper 只拥有 dispatch 边与 handler/close 子图，正文节点、binding transport、回边保留原始身份）；正文从同一 advance-result 的 value 读取与原始 CFG 推导，独立复核。V4 下 close ownership 全部 verified：o5 m28799、o20 m7171、o32 m39073、o32 m40502，以及 m47128 第一处 close；m47128 第二处为 `kBodyDispatch @717`（环境恢复 handler 转发），m42717 嵌套与 m23306 async 入口保持门禁。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试全部通过。

## Round 79 A3h（部分）：close 区域边界与私有状态（cc 审查通过）

- 6 个 `kExternalEntry` 见证均为原始 CFG 中不可达的 ObjectCheck 正常 Commit 边，经可达性证明排除（不是放宽）。`close_boundary`：从 completion relation 导出携带 completion/outcome 的端口，检查全部入边/出边与私有状态 live-out（acc 与寄存器，cell-backed 状态仍拒绝），用户 try 必须核对真实 dispatch/Catch 角色。5 个方法的剩余缺口均为 `kRegionCoverage`：外层 body-protection 范围包含 close 成员集之外的普通循环正文。fixture 中发现一处真实的私有状态 live-out（PC253），该路径保持拒绝。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试全部通过。

## Round 79 A3g（部分）：事件覆盖与真实方法 probe（cc 审查通过）

- 事件覆盖事实（对所有到达状态取合取）与独立复核；用其细化成员分类。7 个真实方法在 V4 下：5 个优先级 verified，ownership 首个缺口都是成员边界上的 `kExternalEntry` 见证（还需完整的区域边界证明来判定是否为合法端口）；m42717 嵌套入口推导停在 `kContinuation`（PC692）；async m23306 停在 `kExternalEntry`（原始 PC99/工作 PC96）。私有状态 live-out、用户 try 排除与嵌套传播待续。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试全部通过。

## Round 79 A3f：外部异常不携带 Hole 的前提（V4，cc 审查通过）

- 用户 2026-10-16 批准独立的运行时前提“外部异常不携带内部 Hole”（Round 79 A3e 已从 pinned runtime 证明 callee 的 `ldhole; throw` 可以跨帧送达 catch）。新增 `kLanguageSourceV4` 与 `ExternalExceptionNoHole()`，`--language-source` 选择 V4；只适用于调用/getter/builtin/native/rejection/resume 来源，本方法自身的显式 throw 仍逐项证明。`catch_payload_domain` 计算逐 catch 的 payload 域事实，只凭该事实细化 close 哨兵的 Hole 分支。m423 Break/Return 的优先级在 V4 下 verified，在默认与 V1–V3 下仍为 missing；ownership 仍为 missing。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变（`--language-source` 的契约标签变为 V4）；扫描 79/80，只有既有的 family_source_cli_test 失败。

## Round 79 A3d：不抛出的比较与哨兵路径（cc 审查通过）

- 路径限定的 `NonThrowingComparison`：由 SSA 值流证明操作数为 undefined/null 时，EQ/STRICTEQ/NOTEQ/STRICTNOTEQ 不抛出（依据 pinned 解释器 FastEqual），裁剪其异常边；Hole 判断是保存 close error 的哨兵，正常路径两侧均为 Hole 时裁剪虚假分支。m423 Break/Return 的剩余见证后移到 PC139/230：Catch payload 是否可能为 Hole 尚无证明（SetException 不排除 Hole），未引入假定。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试全部通过。

## Round 79 A3c：按关闭结果索引的 completion（cc 审查通过）

- `close_outcome_relation`：传播状态同时保存入口、SSA 环境、completion 与 outcome（成功对象、缺失/nullish、getter 抛出、call 抛出、primitive 结果），getter/call 异常保留各自原始出口身份；builder 与 verifier 用相反工作列表顺序独立计算；去掉 outcome 后与 A2 may 关系完全一致。m423 Break/Return 入口五类 outcome 全部出现，优先级仍为 missing：nullish 比较（PC114/205）保留保守的异常边（`kOtherException`），Hole sentinel 路径也保留。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试 5/5。

## Round 79 A3b（部分）：close 摘要与 return 引用（cc 审查通过）

- `close_completion`：重新派生入口，记录原始成员与边，核对 return 引用（base/callee/receiver）与 Throw payload；Throw 入口的优先级 verified（m423 6/6、m451 1/1）。缺口：completion_relation 不记录关闭结果（成功、getter 失败、call 失败、primitive 结果），相同的 Break/Return 出口元组无法区分正常成功与吞掉 close error，因此非 Throw 入口的优先级保持 missing；ownership、嵌套关联待续。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试 4/4。

## Round 79 A3a：从原始代码推导 close 入口（cc 审查通过）

- `close_entries`：从 acquisition、cached-next、done 分支、私有 closed-state 与原始 continuation 推导 close 入口及其 PendingCompletion（Break 目标来自真实 exhaustion 边，Return payload 为原始 SSA，Throw 为每条入边的当前异常），再送入 A2，API 不接受调用方给定的 completion；独立 verifier 以反向支配查询发现 guard。真实 fixture：m423 Break/Return/Throw、m451 Throw 的入口全部推导正确。仍不授予 ownership 与准入。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试 6/6。

## Round 79 A2：相关联的 completion 关系（cc 审查通过）

- `completion_relation`：在原始 ExceptionFlow/SSA 与 RawEventGraph 上传播完整的 PendingCompletion{kind,payload,target} 元组（不拆成独立集合），处理正常 Commit、异常路径、Catch、同时 phi 与嵌套的当前 completion；预付持久化 SSA 环境，预算耗尽时拒绝整个查询；独立 verifier 重算。真实 fixture：Break close 7 个出口元组、Return close 7 个、Throw close 2 个。保守的 may 关系；尚未接入生产，不授予拓扑所有权。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变；相关测试 5/5。

## Round 79 A1：共享原始事件图（cc 审查通过）

- for-of 轨道恢复（Round 79 设计：PendingCompletion{kind,payload,target} 相关追踪，五个门禁增量 A/B/C/II/III，最终上界 6）。增量 A 一次过大，拆片；A1 只做纯重构：把 await_catch_flow 私有的原始事件图（节点、寄存器效果、真实 dispatch、后继、预付 arena）提取为 `raw_event_graph`，接口不依赖 AwaitRegion，coroutine 边作为可选扩展。新增 `raw_event_graph_test`。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；526/620、572/620 不变，0 状态变化，0 文本变化；await/raw_event 测试 3/3。

## Round 78：await catch 输入的原始 CFG 活跃性证明（cc 审查通过）

- await_catch_flow：原始 Before/Commit/Catch/Resume/CallerExit 事件图、预付稀疏闭包、独立验证器；只有正常 Commit 能覆盖旧定义；读优先于写；资源耗尽返回拒绝；只补足快速证明的 kUnprovedPaths。o32 越过原拒绝，转为 effectful close 的 kMultipleExits（for-of 暂停轨道）。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 524 → **526/620**，`--language-source` 570 → **572/620**（o9 RdbDataPersistence、o39 WebSaveImage）；0 回退，0 文本漂移；扫描 75/76，只有既有的 family_source_cli_test 失败。

## Round 77 增量 3：captured default 的 recovery 与发布（cc 审查通过）

- recovery 加入实参入口 → undefined 分支 → provided/missing 提交 → initialized-parameter 定义；只有 missing 路径执行签名表达式，不伪造 ExprId；parameter_recovery 独立重建。kCellParameterRecovery 门禁只对通过验证的方法解除。DevEco es2abc 往返核对 length 2、条件初始化、外层与局部 cell 分离、闭包目标与 HoleGuard。
- cc 独立审查（增量 3）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 521 → **524/620**，`--language-source` 567 → **570/620**（o10 Index、o31 FlowItemNode、o31 SwiperView；签名形如 `(elmtId, isInitialRender, data = __data__) => {...}`）；0 回退，0 文本漂移；扫描 74/75，只有既有的 family_source_cli_test 失败。

## Round 77 增量 2：captured default 的签名与家族贯通（cc 审查通过）

- 联合残余体投影（签名拥有迁移的 read/guard/写回与异常出口，`InitializedParameterCommit` 记录残余初始 store 消费的形参）；SignatureCell 按原始 read site 查找外层存储；签名读取携带 Guarded 义务并入既有格；DefaultSignatureVerify 独立复核。首因前移为 `DefaultSignatureError::kCellParameterRecovery`；recovery 的条件参数事件链留给增量 3。
- cc 独立审查（增量 2）：构建通过；固定集串行 65/65；配对样本逐字节相同；521/620、567/620 不变，0 状态变化，0 文本变化；扫描 74/75，只有既有的 family_source_cli_test 失败。

## Round 77 增量 1：CellParameterDefaultProof（cc 审查通过）

- 密封的联合证明：按参数/cell 数据流发现，独立 verifier 重建索引，核对两条参数选择路径、两个不同存储、guarded 外层读取与异常出口、私有初始化区、body 入口状态（参数测试必须支配 body 汇合点）。3 个目标均 verified，发布不变（仍为 kLength），证明状态作为诊断发布。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；521/620、567/620 不变，0 状态变化，0 文本变化；扫描 74/75，只有既有的 family_source_cli_test 失败。

## Round 75：Evaluation 输入失败证据（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；521/620、567/620 不变，0 状态变化，0 文本变化；扫描 73/74，只有既有的 family_source_cli_test 失败。

- 基线 `4e3e9be9`；保留 HoleProtocolError / CellEvaluationError / LiteralError 和
  missing-shape 叶子及固定大小的 check/op/use/value 证据，builder、verifier、两条 JSON
  路径和 `abc_semantic --record-source` 贯通。原枚举、资源分类、准入和预算不变。
- o8/42040 m42490、o28/41167 m41622、source 下 o15/20252 m20697 均为
  `LiteralError::kDefinition > kLiteralStagedStorage`，allocation op17，原始/工作 PC47。
  跨选择的数组初始化需要保留 indexed [[Define]] 的事件及树/恢复对应；现有暂存路径
  只证明 buffered object 的已有属性赋值，不是消费登记的一处局部遗漏。
- o24/37520 m38333 为 `LiteralError::kFlow > kLiteralStagedAcyclic`：当前检查整个 CFG
  无环，故只有方法位置，没有虚构 PC。需要构造区间的 activation/escape/order 证明。
  按本轮停止条件未实施准入修复。设计与逐目标证据见
  [literal-initialization.md](literal-initialization.md#round-75-evaluation-input-refusal-evidence-2026-10-15)。
- 完整 keep-going 构建通过；固定集串行 **65/65**；新增与直接相关 **5/5**。
  evaluation/literal/cell/hole/tree-failure/source-route/logical-coverage 定向 **47/54**，
  失败仅已登记的七项 literal 测试，未弱化断言。新测试覆盖两条 JSON、真实 CLI、
  PC0/缺失/规范化位置、资源分类、伪造证明、copy/register/block 变体、200/201/400/800
  和精确 byte/work 边界。
- CLI/corpus/failure/receipt/manifest 扫描最终 **72/73**，仅已登记的
  family_source_cli_test 失败。首轮另发现 guarded_captures 的 branch 旧期望缺少新增的
  `EvaluationShapeError::kMissingShape`；补全精确原因链后重跑整个扫描通过该项，
  拒绝状态、禁止发布源码和 TDZ 变异断言均保留。
- 对 explore74c/explore74cs：旧 flags **521/620**、source **567/620**；**0 状态变化、
  0 完整或不完整源码/扩展名漂移**。manifest 只有上述目标的 3/4 条原因证据变化；
  o15 旧 flags 仍为 ModuleEnclosureError=10。无新 complete，新增输出的 Node 检查不适用。
- 日志与逐记录比较：`/private/tmp/abcd-round75/`。未运行全套测试、留出集或 RSS 基准；
  未 commit/push/stash。没有新增源语言前提。

## Round 74 增量 III/IV：Sendable 模块域与 shared 发布（cc 审查通过）
- cc 独立审查（增量 III/IV）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 521/620 不变，`--language-source` 566 → **567/620**（LruCache.ets：首行 `"use shared"`、经真实 ArkTSUtils import 拼写的 GENERIC 字段类型、构造器首条 `"use sendable"`、async 成员内闭包捕获自身的 this/key/value）；0 回退，0 文本漂移；扫描 76/77，只有既有的 family_source_cli_test 失败。

- 基线 `646fb819`；工作区实现，未 commit/push/stash。III 和 IV 均已接入。
- raw/Value/树保留独立 `ModuleDomain`；imm8/wide Sendable external read 保持可抛出、
  正常 acc 提交和 hole guard，没有伪造 initialized。创建上下文、guard、enclosure 与
  recovery 复验域及 import 身份。成员内普通箭头保留其自身捕获环境，外层根捕获仍拒绝。
- `SendableTypeSpelling` 从真实 import binding 与原构造器 [[Set]]/new 路径导出 GENERIC32
  的可重编译拼写（含直接 import 的零深度路径），独立重算；没有新增 import/初始化，
  不声称恢复唯一原始名义类型。未知或歧义拼写仍 `kTypeSpelling`。
- `SharedModuleProof` 独立证明 shared kind/模块表，未冒充 OrdinarySynchronous；完整
  入口恢复仍检查 class/construct/put/export 效果。模块首行 directive 来自该证明；部分
  shared 输出不能发布。新记录 `.ets`/arkts，所有既有输出扩展名不变。
- 最终完整构建成功；固定集串行 **65/65**。新增三项测试 **3/3**，覆盖真实 raw/SSA/tree
  模块域、guard/异常与提交、类型/绑定/owner 变异、shared 导出身份、真实编译往返及
  Node 普通调用差分、200/201/400/800 与精确 byte/work 边界。
- 定向正则 `module|sendable|shared|async|capture|concurrent|source_route|class_tree|recovery`：
  **105/113**；失败仅已登记的 class_tree_source_test、六项 captured_receiver 变体和
  async_semantics_test。`cli|corpus|failure|_receipt|manifest` 扫描 **71/72**，仅已登记的
  family_source_cli_test 失败；更新 LruCache 旧期望后的 tree_failure_cli_test 通过。
- 对 explore74b/explore74bs：旧 flags **521/620**，source **566→567/620**；唯一 manifest
  变化是 o14/24892 LruCache complete，**0 回退、0 既有源码/扩展名/位置文件漂移**。
- 实际 DevEco es2abc `--module --merge-abc --extension=ts --opt-level=0` 往返匹配：
  shared=true、非 CJS/TLA、request/import/export、Sendable class/length0、lock_/32、books_/32、
  instanceCount2、三 async 成员/回调、无额外 sendable env、两次 guarded Sendable slot0 read、
  两次 [[Set]]/四次 put/导出 slot0 顺序及效果事件的 handler 分派。初始化捕获的冗余
  HoleGuard 原始数量不要求相等；其可用性仍由 cell/recovery 证明。Node 不验证共享堆、
  字段类型检查、真实锁与跨线程行为。
- 仍保留静态初始化器、继承、未证明 GENERIC、Sendable local/lazy load、普通内层箭头直接
  读取 Sendable import 的继承域等门禁。ModuleCapturePrefix 没有放宽。
- 更新过期测试：sendable_metadata 的 V3 policy/目标结果，以及 tree_failure 中 LruCache
  的 source 契约 complete 结果；旧契约拒绝继续严格断言。没有修改既有失败测试。
- 日志、逐 record 比较与目标往返报告：`/private/tmp/abcd-round74iii/`。未运行全套测试、
  全语料、留出集或 RSS 基准。独立只读生产审查未发现阻断，不能替代 cc 最终审查。

## Round 74 增量 II：闭合 Sendable 实例类（cc 审查通过）
- cc 独立审查（增量 II）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 521/620 不变，`--language-source` 565 → **566/620**（Sendable.ets：`taskId: number;` + 构造器首条 `"use sendable"` + 两次原始 [[Set]]）；0 回退，0 文本漂移；扫描 73/74，只有既有的 family_source_cli_test 失败。

- 基线 `201e667f`。未 commit/push/stash。V3 的 `SendableOutput()` 现在为
  `kArkDirectiveV1`，V1/V2/其他契约和 `SharedModuleOutput()` 保持原义。
  普通类路径复用原 ClassTree/family，创建种类贯通原始/值/树对应；构造器属性
  绑定实际创建点和池身份。字段为无 initializer 的 primitive/union 存储描述，
  原 [[Set]] 保留；只有实际新发布的 Sendable record 改用 `.ets` / arkts。
- 文件级 Sendable literal 索引按实体共享，创建者复用既有不可变输入，不逐 creation
  重解码整方法；字段 key 实体排序去重，所有缓存、共享控制块和字符串先计费。
  字段解码的 mask/split/key 拒绝缓存为所属类的类型化失败；资源/work 仍归索引预算。
  无可用 TS 模块名拼写返回记录级 kBinding，不伪造指令 PC。静态初始化器、外部
  capture/module 环境、heritage、未恢复成员/前缀、NONE/TYPE_REF/GENERIC 继续门禁。
- 最终完整 `cmake --build build/regression -j 6 -- -k` 成功；新增两项及 Sendable
  相关共 **5/5**。覆盖真实生产准备/完成、错误 creator/pool/kind/mask/member/directive、
  部分恢复/环境/capture、malformed mask 的同文件隔离、模块拼写拒绝、63 种 primitive
  union、200/201/400/800 和精确 byte/work 边界、实际源码发射/重编译与 Node 普通调用。
- 最终固定集串行 **65/65**。期间一次 rich_text worker 未正常返回（约 67 秒），
  单独复跑 **1/1**（13.43 秒），随后完整固定集 **65/65**，未改代码/断言。
  相关定向 **28/30**，仅既有 `tree_structure_test` abort 和 `class_tree_source_test`
  匿名 class 正则期望；CLI/corpus/failure/receipt/manifest 扫查 **70/71**，仅既有
  `family_source_cli_test` owner/origin arena 失败，均未弱化。
- 最终对 explore74/explore74s：旧 flags **521/620** 不变，source **565→566/620**，
  仅 SendableTest（o14/28934）complete；**0 回退、0 既有文本/扩展名/位置文件漂移**。
  原合同仍在 m29066@9 报 SemanticError::kUnsupportedInstruction。
- 真实 `.ets` 按原 record 名用 DevEco `--module --merge-abc --extension=ts --opt-level=0`
  重编译：shared=false；definesendableclass；constructor serialized kind NONE、sendable=false、
  length=1、无 heritage；getTaskId；taskId/NUMBER(1)/instanceCount1；整 record 无额外
  sendable-env；两次有序 taskId [[Set]]；export slot0 与模块表匹配。编译器 hash、
  fixture 命令与 oracle 边界见 [fixture README](../../../tests/integration/fixtures/sendable_source/README.md)。
  Node 不验证共享堆、类型检查或跨线程行为；这些仍是 runtime gap。
- 本轮日志/比较/往返报告位于 `/private/tmp/abcd-round74ii/`，没有跑全套、全语料、
  RSS 基准或留出集。没有改动用户的 sample.tar.gz。

## Round 74 增量 I：Sendable/shared 元数据（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；521/620、565/620 不变，0 状态变化，0 文本变化；扫描 71/72，只有既有的 family_source_cli_test 失败。

- 基线 `544e0854`。本片只交付增量 I，**未开始增量 II**；没有 commit/push/stash。
  raw `ClassCreation` 与 `ValueClassCreation` 保留 ordinary/sendable kind；按实际创建种类
  选择 literal 格式，独立保留成员缓冲、字段直接引用、字段顺序、mask 和实例/静态分界。
  实例字段使用独立的 `SendableFieldPlacement::kInstance`，不会混作 prototype 成员。
- 原始 occurrence 的区域池、constructor/member owner、字段 key 都被复核；元数据验证器
  从不可变输入重算并返回类型化失败。shared 的 absent/false/true 属性与真实 owner/module
  表一起保留，仍不构成 `OrdinarySynchronous`。两个 V3 输出政策仍 disabled，语义和类准备
  门禁保持；原首因和资源分类不变。两条 JSON 路径、receipt 与 abc_semantic 增加固定大小证据。
- 完整 `cmake --build build/regression -j 6 -- -k` **成功**；新增三项及修改的原始类/value
  测试 **5/5**；固定集 `ctest --preset source-regression -j 1` **65/65**；定向 **24/25**，
  仅已登记的 `class_tree_source_test`（匿名 class 正则期望）；CLI/corpus/failure/receipt/manifest
  扫查 **69/70**，仅已登记的 `family_source_cli_test`。未弱化这两项断言。
- 对 explore73c/explore73cs：**521/620、565/620**，0 状态变化、0 既有源码或扩展名变化；
  已 complete 的结构产物也逐字节相同。每组只有 o14/28934、o14/24892 的 manifest 新增诊断，
  原有字段和首因不变。前者确认 fields29289=taskId/NUMBER1；后者 shared/module25407，
  独立 metadata probe 确认 fields25544=lock_/GENERIC32、books_/GENERIC32。
- 真实 DevEco fixtures 已编译并记录 compiler/fixture SHA-256；包含 metadata/owner/pool/field
  变异、JSON 所有原因类型、PC0/缺失 PC、200/201/400/800 和真实 byte/work 准入边界。
  这不是引擎输出 Node 差分或目标重编译：这些仍是增量 II 的未完成验收，不能当作通过。
- 证据：`/private/tmp/abcd-round74/{final-build.log,new-tests.log,acceptance.json,cohort-comparison.json}`。
  设计与边界见 [Sendable/shared](sendable-shared.md)。

## Round 73 增量 III：async concurrent（cc 审查通过）
- cc 独立审查（增量 III）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 521/620 不变，`--language-source` 564 → **565/620**（GetRecentList：`async function(key, value) { "use concurrent"; await lruCache.put(key, value); }`）；0 回退，0 文本漂移；扫描 73/74，只有既有的 family_source_cli_test 失败。

- 基线 `b2d0be5e`，未 commit/push/stash。原始 typed AsyncEnter 选择 async owner；闭合后缀的反向值流证明 resolve/reject → notify → return，通知与返回均使用成功 settlement 的 Promise acc。复制、跳转及分块不依赖相邻模板；每条通知/返回都被唯一端口覆盖。复用原 async owner 证明状态、await/resume、隐式拒绝和用户 handler。不可变原始证据及共享控制块按实际分配预扣，TreeFlow/recovery 重放证明并核对原始/工作来源。
- o14/10719 GetRecentList 完整：m11357 updateBooks 输出 async function，`"use concurrent";` 为首条语句。实际输出直接用 DevEco es2abc 重编译，保持 concurrent kind、sendable=false、async 协议、存在的请求注解 [1]、完整模块表；成功和隐式拒绝各一条 Promise 通知端口。没有改写往返输入或插入假模块读取。
- 对 explore73b/explore73bs：**521/620、565/620**（source +1），0 回退、0 既有源码字节变化。旧 flags 的 manifest 无变化；source 只 o14/10719 改变。目标 CLI/manifest 源码一致，通过 node --check。
- 最终完整 keep-going 构建成功；固定集串行 **65/65**；新增 **2/2**，并发相关 **9/9**。async/concurrent/control-composition/recovery/tree-structure/source-route 定向 **26/28**，仅已登记的 tree_structure_test 和 async_semantics_test 失败；CLI/corpus/failure/receipt/manifest 扫描 **68/69**，仅已登记的 family_source_cli_test owner/origin arena 断言失败。没有弱化这三项断言。
- 真实六函数 fixture 对实际导出执行 Node 普通调用差分：解析值、拒绝类型、微任务轨迹、前后抛出、返回 Promise/thenable、catch-around-await；直接重编译复核方法属性/请求/模块表/两类完成端口。通知变异、200/201/400/800 规模及 bytes/work 边界通过。finally-around-await 夹具保留既有 `AsyncCompletionCheck::kCatchInput > AwaitCatchError` 拒绝，仅验证其原始通知端口，未声称 engine-output 差分通过。taskpool/跨线程仍未验证。
- o14/16446 未修复：m16784 的 PhasedMethodError::kEnvironment 不变；独立下层分析定位 EnvironmentFlowError::kAmbiguousJoin，原始 PC275 / 工作 PC272。H275 有来自不同环境身份的异常入口：PC59 分配后、PC243 pop / PC244 再分配的路径汇合，现有环境格不合并这些身份。
- 证据入口 `/private/tmp/abcd-r73-iii/acceptance.md`；详见 [language-source.md](language-source.md) 增量 III 与 `tests/integration/fixtures/concurrent_async/README.md`。无留出集、全语料、全套测试或 RSS 基准运行。

## Round 73 增量 II：同步 concurrent 完成投影（cc 审查通过）
- cc 独立审查（增量 II）：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 521/620 不变，`--language-source` 561 → **564/620**（TaskpoolCancel、Mock、Worker）；0 回退，0 文本漂移；cli/corpus/failure/concurrent 扫描 71/72，只有既有的 family_source_cli_test 失败。cc 核对 TaskpoolCancel：`"use concurrent";` 是函数体首条语句，函数表达式形式保留。

- 基线 `7eee8402`；未 commit/push/stash。普通 Function 与 verified directive 分离；原始 notify 保留 acc 和调用帧 owner，有限格完成证明、专用事件端口及 TreeFlow/OriginalFlow/recovery 重算贯通。实际输出引用逐项核对请求注解；普通 outer cell（含转发）仍拒绝，ModuleCapturePrefix 的 concurrent 排除未改。
- 三个 record 完整：o14/18164（cancel/delayed）、25688（query）、31477（parallelTask）。collectFrame m16922 的通知证明通过，但 16446 首拒绝推进至另一方法 m16784 的 `PhasedMethodError::kEnvironment`（创建点 m16700@123；没有虚构子 PC）。10719 的 async m11357 明确保留 `kAsync` 门禁，原始/工作 PC10。
- pinned parser 不接受 quoted export aliases。仅实际发射 verified concurrent 的新 record 改用 IdentifierName；当前 formatter 需字符串拼写的 import/re-export/export 名返回 `kModuleSyntax`，Unicode 夹具验证这一覆盖边界。未改写往返编译输入，未改变无 concurrent 输出的格式。
- 最终完整构建成功；固定集串行 **65/65**；相关定向 **14/14**（并发 **8/8**）；CLI/corpus/failure/receipt/manifest 扫描 **67/68**，仅已登记的 `family_source_cli_test` owner/origin 断言失败，未弱化。新完整输出通过 Node syntax check。三个真实 record 的直接 es2abc 往返及六方法真实夹具通过 kind/sendable/注解/请求顺序/模块表与通知完成核对；Node 只验证普通调用值/异常类型/轨迹，不验证 taskpool/跨线程。
- 相对 explore73/explore73s，结果 **521/620、564/620**，0 回退、0 既有完整文本漂移。旧 flags 的 manifest 无变化；source 仅 o14 的 10719/16446/18164/25688/31477 五个候选变化。无留出集、全语料、RSS 基准或全套测试运行。
- 同步 increment 的边界、编译器身份/命令和测试 oracle 见 [language-source.md](language-source.md) 增量 II 及 `tests/integration/fixtures/concurrent_functions/README.md`。日志、逐字段比较、目标表和完整改动清单在 `/private/tmp/abcd-r73-ii/`；入口 `acceptance.md`。async、concurrent 内 class-body 引用普查，以及一个通知对应多个物理 Return 的端口仍严格拒绝。

## Round 73 增量 I：V3 输出政策与 concurrent 元数据证据（cc 审查通过）

- 用户 2026-10-15 批准保留语义的 ArkTS 形式（concurrent/Sendable/共享模块），apply 展开暂不批准。新增 `kLanguageSourceV3` 与三个独立谓词，只有 ConcurrentOutput 启用。方法级并发模块请求注解解析，区分缺失与空注解；目标细化为 `ConcurrentError::kPreparationGate`。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；521/620、561/620 不变，0 状态变化，0 文本变化（`--language-source` 下契约标签由 V2 变为 V3）；cli/corpus/failure/concurrent 扫描 69/70，只有既有的 family_source_cli_test 失败。

## Round 71：直接 SSA 字符串默认参数（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 520 → **521/620**，`--language-source` 560 → **561/620**（Logger：`constructor(prefix = "", domain = 65280)`）；0 回退，0 文本漂移；cli/corpus/failure 扫描 66/67，只有既有的 family_source_cli_test 失败。

- 基线 `8d8febf9`。直接默认值候选保留原始字符串 pool 身份；独立证明复核常量、结果/phi 使用和参数顺序，再经已有 `SignatureString`、原方法常量池和签名验证贯通。`.length` 等式、参数环境边界、打印器及捕获默认值准入未改。见 [实现和边界](family-defaults.md)。
- 对 `explore69/explore69s`：**520 → 521/620、560 → 561/620**。每组只有 o13/3609 Logger 变化，构造器为 `constructor(prefix = "", domain = 65280)`，从 `FunctionAbiError::kLength` 到 complete；两份新输出均通过 `node --check`。0 回退，0 已 complete/partial 文本漂移，其他 record 的 manifest 条目不变。证据 `/private/tmp/r71/cohort.log`、`/private/tmp/r71/comparison/`。
- 完整构建通过；新增 **2/2**；固定集串行 **65/65**；默认参数/签名/常量池定向 **18/18**；CLI/corpus/failure/receipt/manifest 扫描 **64/65**，仅已登记的 `family_source_cli_test`（owner/origin arena）。未改既有测试期望。命令及日志索引 `/private/tmp/r71/acceptance.json`。
- IR/签名单测覆盖错误 pool、数值伪装为字符串、错误参数/顺序/生产者、错误解析文本、漏默认值及 length 不等；200/201/400/800 检查线性工作量及 byte/work 精确边界。真实 DevEco/es2abc fixture 两契约 **88 次 Node 差分、8 个被检出的变异**，覆盖函数/构造器/箭头、连续默认值、required 前缀、missing/undefined、Unicode 和显式对象转换的顺序/抛出。fixture 编译命令及哈希随 README 保存。
- Round 70 的三个 cell-backed 捕获默认值保持拒绝；无 SSA 合流的已消除字符串默认值、一般效果表达式默认值不在本增量。没有新语言前提。未跑留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 69：async 归一化诊断（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；520/620、560/620 不变，0 状态变化，0 文本变化；cli/corpus/failure 扫描 63/64，只有既有的 family_source_cli_test 失败。

- 基线 `40f0d0c1`。新增固定大小 `AsyncCompletionFailure` / `AsyncCompletionCheck`，保留既有错误枚举和资源分类；原始/工作 PC 分开，真实 PC0 与缺失位置分开。下层 AwaitRegion/AwaitCatch 原因、handler/register 与路径未证明证据进入 receipt、manifest 两条 JSON 路径和 `abc_semantic`。见 [四目标、根因和停止边界](round-69-async-normalization.md)。
- 四例拆成 3 个 catch-input 未证明路径（m7950@3459 H3537/v25、m23306@99 H131/v13、m22136@75 H348/v11），以及 1 个 promise 创建前闭包实例化（m58418@18）。前三例不等于已证明实际泄漏；需要原始异常 CFG 上的输入定义/提交证明。后一例需要 private instantiation/escape 证明，不能扩展 prelude 操作白名单。按本轮停止条件仅交付步骤 1；没有新 complete，没有 Node 语义修复声明。


- 最终完整构建通过；固定集串行 **65/65**；新增及直接相关 **4/4**；`async|await|coroutine|control_composition|source_route|tree_failure|family_creation_failure` 定向 **25/26**（仅已登记的 async_semantics_test，bad_variant_access）；`cli|corpus|failure|_receipt|manifest` 扫描 **63/64**（仅已登记的 family_source_cli_test，owner/origin arena）。没有更新或弱化既有测试期望。命令、返回码和完整日志见 `/private/tmp/r69/acceptance.json`。
- 对 explore68/explore68s 的最终逐 record 比较：**520/620、560/620** 不变，0 状态变化，0 complete/partial 文本漂移（含 o32/49868）。每组仅四目标的诊断条目变化，其余 record 条目相同。`/private/tmp/r69/final-cohort.log` 和 `/private/tmp/r69/final-cohort/` 保留证据。没有新输出需要 node --check。
- 新测试覆盖实际 PC0/无位置预算失败、try/handler/branch 原始与工作坐标、两条 JSON 路径、所有 36 个 check 的 envelope round-trip、真实四 ABC × 两契约 CLI 一致性。200/201/400/800 的精确 byte 边界为 29896/30044/59496/118696，低一字节保持资源拒绝。只读复核发现的缺失位置误报 PC0 已修正并测试。未跑留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 68：正常 class-creation 路径的 Guarded activation（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 516 → **520/620**，`--language-source` 556 → **560/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 62/63，只有既有的 family_source_cli_test 失败。

- 基线 `95ef0813`。新增 Guarded-only 原始支配证据：allocation 支配 creation 和唯一 direct store；Language 写入前提、原作用域/激活、初始化 store 来源仍独立验证。工作 IR 的 Mark/VerifyDeferredCells 共享一次预算内支配计算，FamilyTree 持有 deferred 表的真实 charge。未放宽 SourceAccess/Language/Defined、未知闭包写入或 exceptional-parent deferral；未改声明/控制布局或打印。逐例证据与算法边界见 [Round 68](round-68-capture-activation.md)。
- explore67c/explore67cs 对比：**516 → 520/620、556 → 560/620**；每组恰好四个目标变化，o3/55292、o10/52872、o29/12767、o21/12185 全部 complete。0 状态回退，0 已 complete/partial 文本漂移（含 o32/49868），8 份新输出通过 `node --check`。证据 `/private/tmp/r68/cohort/`、`/private/tmp/r68/cohort.log`。
- 最终完整 `cmake --build build/regression -j 6 -- -k` 通过；固定集串行 **65/65**；新增/直接相关 **6/6**；`capture|deferred|guarded|class|local_initialization|cyclic_cells|scope` 定向 **59/72**（13 项均在既有失败清单）；`cli|corpus|failure|_receipt|manifest` 串行扫描 **61/62**（仅既有 family_source_cli_test）。完整日志 `/private/tmp/r68/acceptance.json`，最终补充边界与新测试 `/private/tmp/r68/boundary-tests.log`、`/private/tmp/r68/final-new.log`，最终构建 `/private/tmp/r68/final-build.log`。
- 新单测覆盖原始/工作 CFG 的非支配 allocation、reset、多 store、伪造 store、严格需求拒绝、copy/拆块、200/201/400/800 和原始局部证明/捕获计划/Mark/Verify 的精确 byte/work 边界。真实 es2abc fixture 两契约 **24 次 Node 差分、8 个变异**；分别检出提前声明丢 TDZ，以及保留早读 ReferenceError 但错误共享循环后续值。消息/stack 不作跨 VM oracle。
- 唯一过期期望更新：guarded_captures 的 branch 仍拒绝且无 source，从 ScopeError=3 推进为完整 `EvaluationError=2 > EvaluationObligation=0` 链；其余负例断言未弱化。独立只读代码复核未发现阻断，补齐了工作支配与预算/activation 反例。不支持的循环环境复制 join 仍按原类型化原因拒绝；无新语言前提。未跑留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 67：闭合普通后代类生产贯通（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 513 → **516/620**，`--language-source` 552 → **556/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 63/64，只有既有的 family_source_cli_test 失败。输出形如 `(class SocketInfo {...}).prototype;`：es2abc 定义类后会读取 prototype，而类值在该函数中未被使用，所以这是对字节码的忠实投影；可读性另议。

- 基线 `640dd19f`。本次窄切片接通无 creator-cell 需求、无 heritage、无静态初始化器的普通后代类；复用 record-root 的 CreatorClasses / PreparedFamily，真实 occurrence、Storage、CaptureTree、creation OpId 贯通准备与完成。冻结前收集需求；非空/延迟需求保留独立类型化拒绝，不移动声明。完整 owner 范围、嵌套类自由名预留、完成后实际 owner 覆盖、真实 creator 的 FamilyWrites 屏障均独立复验。见 [实现、边界和逐目标表](round-67-closed-descendants.md)。
- 对 explore67b/explore67bs：原 flags **513 → 516/620**，source 契约 **552 → 556/620**；**0 状态回退、0 已 complete/partial 文本漂移**，包括 o32/49868。两组 manifest record 条目仅四个 o18 目标变化。52728、59564、60829 两组均 complete；63861 仅 source 契约 complete，原 flags 的下一叶为 m64229/PC62 的 `CaptureCellError=3 > CaptureError=1 > ScopeError=3`（ordinal2、depth0/slot7）。7 份新增 complete 输出均通过 `node --check`。证据 `/private/tmp/r67c-delivery-cohort/` 和 `/private/tmp/r67c-delivery-cohort.log`。
- 最终完整 keep-going 构建通过；固定集串行 **65/65**；新增/扩展 **8/8**；`class|capture|deferred|guarded|family|creation|recovery` 定向 **72/86**（14 项均为下方既有失败，未改断言）；`cli|corpus|failure|_receipt|manifest` 扫描 **60/61**（仅既有 family_source_cli_test）。验收命令及日志 `/private/tmp/r67c-delivery-acceptance.json`。真实 es2abc fixture 的两契约 Node 差分覆盖 construction、[[Set]]/父 setter、throw、函数/方法 creator、多次 loop 创建、copy/branch 变体和自由全局 `$value0` 与 creator 临时名冲突；[[Define]]/删除 throw 变异检出。CLI/manifest 的 capture/deferred/heritage/nested 拒绝原因与位置一致。
- 200/201/400/800 宽度与普通函数深度的生产发现/准备及精确 byte/work 边界通过。独立整 record 探针：width200/201/400 complete，width800 仍达既有 FamilyEnclosureError::kResourceLimit；depth800 导出 complete，但生成的嵌套表达式耗尽 Node 默认 parser stack，`node --stack_size=8192 --check` 通过（原始函数声明 fixture 默认 stack 可通过）。不把准备阶段证明当作无限宽度/深度的端到端保证，未提高任何 cap。
- 保留范围：capturing/deferred/heritage/static initializer、requirements-only 类成员继续创建类、phased creator；更深层类任务图和声明 fulfilment 尚待后续。无新源语言前提。只读复核未发现阻断；补齐其指出的全局名冲突测试。未跑留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 67 Increment II 基础 WIP（cc 审查通过；生产贯通待续）
- cc 独立审查（增量 II 部分）：构建通过；固定集串行 65/65；配对样本逐字节相同；513/620、552/620 不变，0 状态变化，0 文本变化；cli/corpus/failure 扫描 60/61，只有既有的 family_source_cli_test 失败。

- 基线 `97ca420a`。新增 requirements-only 类成员准备状态及禁止 Finish 的类型化门禁；按 occurrence 汇总类成员家族需求，交给既有 bottom-up 格处理；CellPlan 支持在真实 ClassCreation 环境解析需求；实际 creator Storage 贯通类根绑定、独立复核及 ClassRootWriteInput。纯转发 creator 的真实 es2abc 单测证明：缺少 demanded storage 拒绝，补齐后绑定成功。见 [实现边界和剩余依赖](round-67-class-requirements.md)。
- **未完成 II**：尚无统一的嵌套类准备任务图；生产入口仍保留 Increment I 的 gate。未接通冻结前声明决策、嵌套类全 owner 范围与 ReferenceNames、真实 enclosure 下的完成及 FamilyWrites 非根屏障验证；III 未启动。没有新增 complete，没有 Node 端到端声明。
- 完整构建通过；固定集串行 **65/65**；新/扩展测试 **5/5**；定向 **65/79**（14 项均为既有失败）；CLI/corpus/failure/receipt/manifest 扫描 **58/59**（仅既有 family_source_cli_test）。新增测试含两契约下 18 个真实 ABC 案例、200/201/400/800 宽度和成员内转发深度、需求/规划/绑定的精确 byte/work 边界及错 occurrence/creator/op/storage 反例。
- 对 explore67/explore67s：**513/620、552/620** 不变，80 份 manifest 逐字节相同，已有 complete/partial 源码逐字节相同（含 o32/49868）。四目标均仍为 FamilyCreationCheck=14。证据 `/private/tmp/r67ii-final-cohort/`，验收日志 `/private/tmp/r67ii-acceptance.json`。未运行留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 67 Increment I：普通后代类准备发现（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；513/620、552/620 不变，0 状态变化，0 文本变化；cli/corpus/failure 扫描 59/60，只有既有的 family_source_cli_test 失败。

- 基线 `220cd6da`。从 record_tree 提取共用的布局发现、成员准备与完成协调；保持 record-root 顺序、命名和 owner 分配。普通后代在现有显式 family DFS 中保留真实类义务，按 occurrence/creator/pool/revision 独立验证后返回 `kClassPreparationGate`，不发布类体。后代完整 owner 范围仍须等成员家族计数；不以直接成员数伪造范围。见 [设计与验证记录](round-67-creator-classes.md)。
- 对 explore66/explore66s：**513/620、552/620** 不变，0 状态变化、0 complete/partial 文本漂移，含 o32/49868。完整 manifest 只有四个 o18 目标各两组 flags 的 `source_failure` 改为 gate 14；其余字段不变。证据 `/private/tmp/r67-final-cohort/`。
- 完整 keep-going 构建通过；固定集串行 **65/65**；新增/扩展 **4/4**；class/capture/deferred/guarded/family/creation/recovery 定向 **65/79**（14 项均为下方既有失败）；CLI/corpus/failure/receipt/manifest 扫描 **58/59**，仅既有 family_source_cli_test。真实 es2abc 200/201/400/800 宽度/深度、精确 byte/work 边界、错 pool/creator、重复或遗漏 occurrence、owner 冲突变异通过。未运行留出集、全套测试、RSS 基准；未 commit/push/stash。
- Increment II/III 尚未实施：类成员家族需求汇总、真实 creator storage/声明 fulfilment、ReferenceNames、enclosure 与 FamilyWrites 屏障贯通；phased creator 不变。没有新增源语言前提，也不声称后代类已可执行或通过 Node 差分。

## Round 66：FamilyFile 创建拒绝定位（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；513/620、552/620 不变，0 状态变化，0 文本变化；cli/corpus/failure 扫描 58/59，只有既有的 family_source_cli_test 失败。

- 基线 `bd4029c7`。五例在两组 flags 下相同：o18 四例为普通后代函数内的 ClassCreation 进入函数专用 BindCreation，实际叶子为 `FamilyFileError=1 > FamilyCreationCheck=9 (FunctionBinding) > CreationError=0`；o36/19453 为 phased 家族根的 ClassCreation 不在函数创建索引中，叶子为 `FamilyFileError=1 > FamilyCreationCheck=8 (PhasedSite)`。m60156 原始 CFG 的 PC128→174、PC192→229 跳转绕过先前 return，PC232 的类创建可达。逐例表与停止依据见 [round-66-family-creations.md](round-66-family-creations.md)。
- 所有 13 个 kCreation 检查有固定大小的类型化证据：实际创建 method / Op / instruction / 原始与工作 PC，家族 root / occurrence，方法作用域内 constructor / literal pool 身份，以及后代的独立 incoming creation 来源。普通 BindCreation 的真实底层错误不再折叠。route/manifest、record-entry JSON 和 abc_semantic 共用证据；失败枚举值和资源分类不变。无新生产索引、无新缓冲、失败时 O(1) 读取已有事实。
- 按本轮停止条件只完成步骤 1：现有 ClassTree 准备/组合及 FamilyWrites 验证只接入 normal record 根，后代类需要跨家族准备、捕获/声明与类屏障对应；phased 类还需异常相位对应。没有删除类、忽略创建或放宽局部准入。
- 对 explore65/explore65s：**513/620、552/620** 均不变，所有 record 状态不变，已有 complete/partial 文本逐字节不变；每组恰好五个目标仅 `source_failure` 字段变化。输出 `/private/tmp/r66-cohort/`，构建、CFG、CLI、测试与比较日志 `/private/tmp/r66-evidence/`。
- 完整 keep-going 构建通过；固定集串行 **65/65**；新增 **2/2**；family/creation/class_tree/class_omissions/source_route/tree_failure 定向 **26/28**，仅既有 `family_source_cli_test`、`class_tree_source_test` 失败。CLI/corpus/failure/receipt/manifest 扫查 **57/58**，仅既有 `family_source_cli_test` 失败。`class_deferred_cli_test` 的 loop 反例仍严格拒绝；将折叠叶子期望改为实际 `FamilyFileError=1 > FamilyCreationCheck=8`，并加强创建/后代来源断言，原 TDZ/Node/变异断言未改。新单测包含 13 种检查、位置/错误枚举变异、两条 JSON 通路、资源分类和 200/201/400/800 固定大小诊断往返；未声称新增恢复算法的精确预算或 Node 语义差分。未运行留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 65：成员调用参数中的保留值 fallback（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 510 → **513/620**，`--language-source` 549 → **552/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 57/58，只有既有的 family_source_cli_test 失败。cc 核对 ComputedProperty 输出为装饰器降级的标准形态 `Object.defineProperty(proto, "sum", decorate(...) || descriptor)`。

- 基线 `3cb1e433`。o21 四例均为 normal：callee 在 B5、调用在 B8；子调用已是 predicate snapshot，phi 在真分支保留该结果、假分支读取此前保存的 fallback。raw logical region 已发现，但 logical 路线要求 arm 内 `kPhiInput`，conditional 路线又让给 logical owner，形成发现缺口。不是 Round 46 暂缓的联合 consumer 准入。逐方法 Op/PC/phi 证据见 [round-65-retained-call-selections.md](round-65-retained-call-selections.md)。
- 只为未满足成员 Reference 的实参树保留现有 conditional/snapshot 证明，复用反向区间构造、正向验证及 TreeFlow/OriginalFlow/recovery。未改 consumer eligibility、catch、声明、命名或打印；无新前提。两个新索引预先计费，线性构建，总复杂度不超过既有 O(N log N)。
- 两套 cohort 对 explore64/explore64s：**510 → 513/620、549 → 552/620**，0 回退、0 已 complete 文本漂移。每套仅四个目标变化：15203、18179、23526 complete；16320 的入口问题消除，转到 m17082@171 的 CallReferenceError::kNotInline（call Op70/property Op8，Root/CrossRegionValue）。六份新增 complete 输出均通过 `node --check`。
- 完整 keep-going 构建成功；固定集串行 **65/65**；新增 **2/2**（104 次 Node 差分、12 个变异检出）；`retained_call_selection|call|reference|logical|selection|evaluation|recovery|original_flow` 定向 **68/69**，仅既有 phased_arm_selection_source_test；`cli|corpus|failure|_receipt|manifest` 扫查 **55/56**，仅既有 family_source_cli_test。没有修改既有失败或过期期望。
- IR 测试含 consumer/phi/树事件变异、copy/寄存器/直线前缀拆块、200/201/400/800 精确 work/byte 边界和独立 tree/recovery 验证。两个兄弟选择、join 到 consumer 的跨块限制仍开放，不把它们称为语言约束。证据在 `/private/tmp/r65-evidence/`；双 cohort 输出在 `/private/tmp/r65-first-cohort/`。未跑留出集、全套测试或 RSS 基准；未 commit/push/stash。

## Round 64：内部值诊断与循环 cell 初始化（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 509 → **510/620**，`--language-source` 547 → **549/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 55/56，只有既有的 family_source_cli_test 失败。`async_semantics_test` 在会话起点 22e7423a 上同样 rc 134，cc 将其补入既有失败清单。

- 基线 `3a8b010e`。六例拆为 3 个循环局部 cell 初始化门禁、2 个静态初始化器 self-capture 未获语言值证明、1 个无 guard 外部模块读取。新增固定大小的 `InternalValueEvidence`，保留真实 SSA producer / observer / read ordinal 或 cell / allocation / store；未知值域不误报成确定 Hole。两条 JSON 路径、route receipt、CLI 和 omitted members 均贯通。
- 只修最大局部组：对原先未能闭合的循环读取，用 allocation → store → read 的支配证据证明本次激活已初始化；所有写入仍需 Language 验证，未知闭包写入保持严格。工作 IR 的独立 cell 初始化验证器重算对应关系。未改 guard、catch、控制布局或声明放置规则，无新源语言前提。
- 双 cohort 对 explore63/explore63s：**509 → 510/620**、**547 → 549/620**，0 状态回退，0 原已 complete 文本漂移。CustomAnimationTab 两套 flags 从 partial 到 complete；OperationNodeTree 在 source flags 下 complete。assertDeepEquals 进至 m40502 @409 的 for-of 多出口 close-region 拒绝。另 o24/37520 的首拒绝前移到 m38333 的 UnsupportedOperation，状态不变。六例表和 partial 类补全的文本差异说明见 [round-64-internal-values.md](round-64-internal-values.md)。
- 完整构建通过；固定集串行 **65/65**；新增及诊断通路 **6/6**（Node 100 次差分、6 个变异）；定向 **64/78**。13 项在既有清单，另 async_semantics_test 已在干净 `3a8b010e` 临时副本重建复现相同 bad_variant_access/134，未改断言。CLI/corpus/failure/receipt/manifest 扫查 **54/55**，仅既有 family_source_cli_test 失败。新完成的三份 flags/record 输出均通过 node --check。未跑留出集、全套测试或 RSS 基准；未提交。

## Round 63：遗漏成员诊断与 phased ValueBranch 前缀（cc 审查通过）

- A：`source_omitted_members` 发布每个遗漏类成员的类型化首拒绝与位置（两个 partial class 的根因都是 `SemanticProofError::kInternalValue`）。B：3 个 phased Root 实为 Commit 上的 ValueBranch，已有 selection 证明；把向 phi 临时变量的条件赋值按原顺序放进 decision RHS 的逗号表达式，TreeFlow 独立核对。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 506 → **509/620**，`--language-source` 544 → **547/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 57/58，只有既有的 family_source_cli_test 失败。

## Round 62：DecisionPrefix（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 501 → **506/620**，`--language-source` 539 → **544/620**；0 回退，0 文本漂移；cli/corpus/failure 扫描 53/54，只有既有的 family_source_cli_test 失败。cc 对照原源码核对 KeyboardController：`isShiftKeyHold` 与原文几乎一致；调用处 `!(A && B) || C` 与原 `A && B && !C` 按德摩根律等价，分支互换，短路求值顺序相同。

- 基线 `fc7b648f`；证据先行重数两套 explore61：各 **12** 个首拒绝，集合相同。`DecisionPrefixError` 保留实际失败检查，`prefix_event` 与控制位置分开，原始/工作 PC 来自 origin，Try 单元保留 synthetic 身份；贯通两条 JSON 路径及 abc_semantic。逐 record 表见 [round-62-decision-prefix.md](round-62-decision-prefix.md)。
- 证据分为 **8 个 normal 的已验证 LogicalValue 前缀、3 个 phased root 分支、1 个 Try 单元**。本轮只修第一组：树发射消费现有 selection 的原始 phi/arms/join，TreeFlow 独立重算并验证，选择的边不再作为空直线边重复消费。没有新识别模板、联合 predicate/keep-edge 准入、catch/控制/declaration 改动、新前提或 recovery 豁免；未改变 for-of 暂停边界。
- 最终双 cohort 对 explore61/explore61s：**501 → 506/620、539 → 544/620**；**0 状态回退、0 已完成文本漂移**。每组只变动这 12 个目标：5 complete、2 明确 INCOMPLETE class、1 后续 LoopExits、4 保持拒绝并增补证据。新增完成输出两套共 10 份全部通过 `node --check`。partial class 不算完成；目前该路径的 manifest 缺少被省略成员的具体叶子/位置，已如实记录。
- 完整构建 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；`decision|logical|selection|evaluation|tree_failure|recovery|original_flow` 定向 **59/61**，仅既有 `phased_arm_selection_source_test`、`decision_snapshots_source_test` 失败；`cli|corpus|failure|_receipt|manifest` 串行扫描 **51/52**，仅既有 `family_source_cli_test` 失败（owner/origin arena 断言）。没有改这些失败断言。
- 新增 `decision_selection_prefix_test`、`decision_selection_prefix_cli_test`，加 `tree_failure_test` 扩展均通过：copy/寄存器/拆块、statement/expression 两种前缀、错误 join/selection/arm/缺失与重复事件变异、recovery 的已验证输入与 revision 检查、200/201/400/800 精确 byte/work 边界。最小预算 **13,569,949 / 13,635,762 / 27,125,765 / 54,237,397 bytes**，work **4,820,569 / 4,844,794 / 9,744,722 / 19,697,078**。真实 es2abc fixture **1,344 次 Node 差分、10 个变异检出**，README 登记命令、sha256 与 oracle 边界。
- `evaluation_failure.mjs` 的两项过期期望改成真实结果：DocsSample KeyboardController 为 partial class，Solutions KeyboardController 为 complete，均比对 CLI/manifest 源码；`tree_failure.mjs` 新增真实 phased prefix 的精确拒绝位置检查。
- 日志：`/private/tmp/r62-full-build-final.log`、`r62-fixed.log`、`r62-targeted.log`、`r62-sweep.log`、`r62-final-cohort.log`、`r62-comparison.json`；最终导出 `/private/tmp/r62-final-cohort/explore62{,s}`。未 commit/push/stash，未运行留出集、全套测试或 RSS 基准。

## Round 61：LogicalCoverage（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 500 → **501/620**，`--language-source` 537 → **539/620**（assertClose、GridLayout）；0 回退，0 文本漂移；cli/corpus/failure 扫描 51/52，只有既有的 family_source_cli_test 失败。

- 基线 `94e298d8`，证据先行：o32/28894 m29074 Op65/PC174 → Op101/PC258（Use111），o7/13863 m14290 Op201/PC508 → Op245/PC633（Use276），均为 `kConsumedEvent`：已登记 `kLogicalValue`，但消费目标属于 LiteralPlan 的 `kInitializer`，普通 Domain 不遍历其输入。不是 Round 46 的 predicate/keep-edge 联合义务。临时插桩已全部撤回。
- 固定大小 `LogicalCoverageEvidence` 区分 ValueMap / RouteMember / ForwardedRegistration / ConsumedEvent，保留实际位置、consumer、登记与覆盖状态，贯通 route/record-entry/JSON。逆序构建只有在所有选择的真实输入消费均通过区间证明后才提交 route 及成员；不完整候选保留原 phi/临时表示。正序验证器仍独立重算；无 TreeFlow、控制、声明、literal 准入或资源上限改动。详见 [selection-consumers.md](selection-consumers.md#atomic-route-coverage-round-61)。
- 完整构建 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；新测试加 JSON 通路 **3/3**；`logical|evaluation|selection|decision` 定向 **52/54**，仅既有 `phased_arm_selection_source_test`、`decision_snapshots_source_test` 失败；`cli|corpus|failure|_receipt|manifest` 扫查 **50/51**，仅既有 `family_source_cli_test` 失败。未改这些既有失败断言。
- 新增 `logical_coverage_test`、`logical_coverage_cli_test`：四类 mismatch 变异、部分 route 保留/终止、copy/寄存器/拆块、200/201/400/800 和精确 byte/work 边界；真实 es2abc fixture **112** 次 Node 差分、**10** 个变异检出。规模测试最小 scratch 预算为 3,988,312 / 4,008,235 / 7,972,912 / 15,942,112 bytes，work 为 1,777,364 / 1,786,243 / 3,566,587 / 7,158,200。
- 两组 exploration 对 explore60/explore60s：原 flags **500 → 501/620**，`--language-source` **537 → 539/620**；**0 状态回退、0 已完成文本漂移**，仅两个目标的 complete 增益产生诊断变化。assertClose o32/28894 在两组 flags 下 complete；GridLayout o7/13863 只在 source 下 complete，旧 flags 的 `DerivedProjectionError=1`（m14399，无 PC）保持不变。新完整输出全部 `node --check` 通过。
- `evaluation_failure.mjs` 的两个旧拒绝期望改为严格 complete 和 manifest/abc_semantic 完整源码一致性；其他四个后续拒绝期望不变。
- 证据：`/private/tmp/r61-evidence-o32/manifest.json`、`r61-evidence-o7/manifest.json`（修复前的类型化证据）；`r61-build-final.log`、`r61-fixed.log`、`r61-new-tests-final.log`、`r61-targeted.log`、`r61-sweep.log`、`r61-cohort.log`；导出在 `/private/tmp/r61-cohort/`。未运行留出集、全套测试或 RSS 基准；for-of 继续暂停。

## Round 60：DecisionEdgeCopies（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 498 → **500/620**，`--language-source` 535 → **537/620**（ScanSize、Filter；Filter 含三个原生 for-in，`node --check` 通过）；0 回退，0 文本漂移；cli/corpus/failure 扫描 50/51，只有既有的 family_source_cli_test 失败。

- 基线 `326fda68`。证据先行：o20/10622 m11730 PC139 e10 为 `v24 ← v23`（Use148）；o25/33281 m33743 PC421 e12 为 `v28 ← v27`（Use319）；o32/43537 m44496 PC252 e203 为 `v26 ← v35`（Use114）。均是最后谓词直接到 join 的 taken 边、单步无 cycle 临时量；真正的首拒绝位于 `OrientBranches`，早于 `EmitDecision`/`RequireNoCopies`。临时诊断已移除。
- 在原标量谓词的条件执行边上复用已验证的 phi copy schedule，表达为 `predicate ? (yes copies, true) : (no copies, false)`；无 copy 的 decision 不变。TreeFlow 独立检查条件臂、极性、顺序、唯一消费、末尾 Boolean；TreeEdgeFlow 共用语句 copy 的身份/临时量/定义检查，原有 OriginalFlow/recovery 验证边限定定义。未改变控制计划、声明、catch staging、打印器或资源上限。见 [loop-discovery.md](loop-discovery.md#decision-edge-copies-round-60)。
- 完整构建 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**。decision/edge-copy/phi-copy/control/logical/evaluation/recovery 定向 **40/41**，仅既有 `decision_snapshots_source_test` 失败；`cli|corpus|failure|_receipt|manifest` 扫查 **49/50**，仅既有 `family_source_cli_test` 失败。
- 新增 `decision_edge_copies_test` 与 `decision_edge_copies_cli_test` **2/2**：taken/fallthrough、copy/拆块、swap cycle schedule、错边/hoist/drop/duplicate 变异、200/201/400/800、精确 byte/work 边界；真实 es2abc fixture **96** 次 Node 差分、**6** 个源文本变异检出。200/201/400/800 的构建 scratch 最小预算为 8,148,463 / 8,188,154 / 16,283,271 / 32,552,887 bytes，work 为 1,674,167 / 1,684,143 / 3,393,649 / 6,811,969。
- 严格更新两处过期期望：`for_in_evaluation.mjs` 将 Filter 的旧 DecisionEdgeCopies 拒绝改为 complete、三条 native for-in 及 CLI/manifest 源码一致性；`phased_shared_decision_refusal_test` 的 catch-staging 例仍拒绝，首错从 copy 门禁前移后的 `kControl` 改为实际 `kOwnership / kCatchStaging`，另组仍严格为 `kOwnership / kExpressionOwnership`。没有放宽 staging。
- 对 explore59/explore59s：**500/620、537/620**（各 +2），**0 回退、0 已完成文本漂移**。每组仅三个目标诊断变化：ScanSize o25/33281 与 Filter o32/43537 complete；CustomAnimationTab o20/10622 → m12066 block3/control3 的 `FunctionTreeError=0 > TreeObligation=3`（DecisionPrefix，无可发布 PC）。新增完成文件两套 flags 均通过 `node --check`。
- 证据：`/private/tmp/r60-o{20,25,32}.diag`、`r60-full-build-final.log`、`r60-fixed.log`、`r60-targeted-final.log`、`r60-sweep.log`、`r60-cohort.log`；导出在 `/private/tmp/r60-cohort/`。未 commit/push/stash，未运行留出集、全套测试、RSS 基准；for-of 继续暂停。

## Round 59：SnapshotCandidate 一致性（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；498/620、535/620 不变，0 回退，0 文本漂移；`snapshot_syntax_test` 在 a0302edb 上同样 rc 134（既有）。cc 另修正 `tree_failure.mjs` 中 o5/28303 的过期期望（Round 53–55 后首错为 m28799 TryId 0 的 kMultipleExits，body 1146/handler 1171），并对所有 cli/corpus/failure 类测试做了全量扫描：49 项中只有既有的 family_source_cli_test 失败。

- 基线 `a0302edb`；for-of 按用户决定暂停。两个目标 o8/10284 m12516、o28/10155 m11832 的真实失格分支一致：op24/PC59 的 Use34 消费者 op33/PC82 在构建时为 Root，logical-left 规划后为 LogicalLeft，最终候选报 `kConsumerPlacement`。临时追踪已移除，固定大小类型化候选证据保留并贯通两条 JSON 路径。
- snapshot 在 logical-left 规划后、logical route 提交前按同一候选证明确认；失格者恢复原位置的物化定义，并沿已有有界依赖遍历保留输入保存赋值。没有 verifier catch/retry、准入放宽、控制或声明位置改动。见 [expression-snapshots.md](expression-snapshots.md#snapshot-candidate-commit-boundary-round-59)。
- 完整 `cmake --build build/regression -j 6 -- -k` 成功；固定集 `ctest --preset source-regression -j 1` **65/65**；snapshot/logical/evaluation/selection 加 tree_failure/source_route 定向 **47/51**。四项既有失败：snapshot_syntax_test 与 snapshot_syntax_source_test（同一底层 :109 位置断言，Round 36 日志已有）、phased_arm_selection_source_test、decision_snapshots_source_test。未改其断言。
- 新增 snapshot_candidate_test 与 snapshot_candidates_cli_test **2/2**：copy/寄存器/拆块、错误/重复/遗漏消费、200/201/400/800 和精确 scratch/work 边界；真实 es2abc fixture **36** 次 Node 差分、**6** 个检出变异。tree_failure_test 验证所有新 sub-reason、PC0/缺失 PC 与两条 JSON 路径。evaluation_failure_cli_test 严格固定两个目标的新首错，并把已在 explore57/s complete 的 o23/4775 过期 print 期望更新为源码一致性检查。
- 对 explore57/explore57s：**498/620、535/620** 不变，**0 状态回退、0 文本漂移**。每组仅两个目标首错变化：o8/10284 → m11969 block6/control6；o28/10155 → m11285 block6/control6，均为 `FunctionTreeError=0 > TreeObligation=3`（DecisionPrefix，无 PC）；未越界修复。
- 证据：`/private/tmp/r59-evidence-o8.json`、`r59-evidence-o28.json` 及同名 `.trace`；`r59-build-final.log`、`r59-fixed.log`、`r59-targeted.log`、`r59-cohort.log`；导出在 `/private/tmp/r59-cohort/`。未 commit/push/stash；未运行留出集、全套测试或 RSS 基准。

## Round 57 增量 A（部分）：迭代器键解析与候选扫描（cc 审查通过）

- 设计（Round 57）获批：控制构造前用 IteratorProtocolScan 证明区域所有权；ProtocolCloseUnit 按完成种类分端口，循环骨架保留原控制身份；区域显式标记为 OrdinaryTry/Inactive/ProtocolOwned；关闭优先级从展开代码的值流证明；分 A/B/C/II/III 五个门禁增量。
- 本次交付：类型化 `IteratorKey`（不运行 TreeConstants 与名称规划）；`iterator_protocol_scan` 产出候选事实（acquisition 身份、唯一候选 next 定义、return 读取派发的区域与外层 handler）；`VerifyIteratorCandidates` 独立核对候选，不产生所有权。尚未完成：动态激活/advance 证明、close 完成值流、VerifiedProtocolRegionOwnership、PhasedBody 接入与诊断输出。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；498/620、535/620 不变，0 状态变化，0 文本变化；新测试 1/1。

## Round 55：kMultipleExits 位置证据（cc 审查通过）

- 固定大小的区域/出口证据（TryId、body/handler 原始与工作 PC、原始 EdgeId 与 continuation），贯通 route/record-entry/JSON；仅在拒绝时做一次计入 work 预算的线性扫描。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；498/620、535/620 不变，0 状态变化，0 文本变化。cc 的“外层循环体保护区”假设被证据否定：首个冲突是 IteratorClose 内保护 `return` 读取/调用的 TryId 0，两个正常出口进入完成选择代码。下一步由 IteratorCloseEvidence 拥有内层关闭保护区、保存的异常及完成优先级。

## Round 54：不可达 handler 的 inactive 区域投影（cc 审查通过）

- 从原始 ExceptionFlow 重算正常与异常可达性；只有 handler 整段不可达、且没有可达事件派往它时，才生成类型化 inactive 记录（保留 TryId、范围与 protected 指令分类计数）；inactive 区域不分配 try/catch，原始索引保留；recovery 独立重算完整 inactive 集合。kRegion 拒绝补上 region 与 body/handler 位置。新增单元与真实 es2abc（O0）fixture；默认优化产物的 handler 长度为 0，保持带位置的 `kHandlerShape` 拒绝。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；498/620、535/620 不变，0 状态变化，0 文本变化；定向 5/5。诊断变化仅 6 条：5 个 for-of 方法改为 `kControl > kMultipleExits`，driver 的 kRegion 补全为 `kLayout > kCrossingScopes`（region 4，PC 777/803）。

## Round 53 增量 I（部分）：标准迭代获取契约与原始语义（cc 审查通过）

- 用户 2026-10-14 批准第五项源语言前提“标准迭代获取”：新增 `kLanguageSourceV2` 与独立谓词 `IterationAcquisition()`，`--language-source` 选择 V2；V1 的语义、枚举值与序列化名称保留。接受的差异：@@iterator 不可调用或返回非对象时原生 for…of 更早抛 TypeError。不在此前提内、须逐循环证明的：next 缓存、done/value 顺序、关闭优先级（language-source.md）。
- 原始语义：同步 GETITERATOR imm8/imm16 → `AcquireIterator`/`ValueIteratorAcquire`（可能执行用户代码与抛出，成功后提交，不伪造 Object 结果域）；`throw.ifnotobject` → `ObjectCheck`/`ValueObjectCheck`。新增 `iteration_semantics_test`。
- 新阻塞：5 个方法在求值前停在 `PhasedMethodError::kControl > ExceptionControlError::kRegion`，原因是保留了 handler 不可达、没有 CatchBinding 的区域（ExceptionPlan 允许，ExceptionTopology 拒绝），需要有可达性证明的 inactive-region 投影。两个 RpcTool 停在其他子函数的捕获初始化。
- cc 修正 `language_source_corpus.mjs`：Round 44 起 FindAndListenAudioOutputDevice 在旧 flags 下也完成（该过期期望当时未被定向集覆盖）。
- cc 独立审查：构建通过；固定集 65/65（rich-text 首跑 worker 超时，重跑通过）；配对样本逐字节相同；498/620、535/620 不变，0 状态变化，0 文本变化；定向 15/15。

## Round 52 increment III：OriginalFlow/recovery 联合验证与发布（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 497 → **498/620**，`--language-source` 534 → **535/620**；0 回退，0 文本漂移；for-in 测试 11/11。cc 核对 assertContain 的首个原生 `for ($key10 in actualValue)` 输出语义一致；可读性（空 then、尾部 `continue`）另议。

- 基线 `5b361344`，工作区未提交。OriginalEnumeration / FlowEnumeration 分离 acquire、next 的 Before/Commit、done、success-only KeyWrite/KeyCommit；内部 enumerator/next-result 不伪造源码变量或 ExprId。初始 draft 和每次 BuildRecoveryFlow 都复验原始事件、输入身份、边与提交。真实 key 读取必须由成功 KeyCommit 支配；写入 TDZ 用 reset-aware 声明事实证明。
- ForwardedException 与 PhysicalCatch 分开；逐入口重新核对同 payload、无观察前缀和最终目的地，反向 Kahn 检查全部路径终止。没有删除 handler 一致性义务，也未简化其他 catch。只对全部证明通过的方法移除 kForInRecovery 发布门禁；follow/decision 与原 LoopId 不变。
- 完整 `cmake --build build/regression -j 6 -- -k` **成功**；最终固定集 `ctest --preset source-regression -j 1` **65/65**；定向 **40/41**，唯一失败为此前已登记的 `tree_structure_test`（abort，未修改断言）。for-in **11/11**。新增真实 es2abc fixture 经引擎导出后做普通对象 Node 差分，另有原始 Commit/exception/identity/done、key 提前/耗尽写入、continue、handler payload、声明遗漏变异及 200/201/400/800 精确预算。
- 对 `explore52b/explore52bs`：**498/620、535/620**（各 +1），**0 状态回退、0 文本漂移**；仅四个目标 record 的首拒绝诊断变化。assertContain 新完整且两套 `node --check` 均通过。六个目标循环均通过生产 draft + OriginalFlow/recovery；DataDriver 首拒绝仍为 m42717@153 unsupported，Filter 转到 m44496@252 decision edge copies，core 转到 m21280@599 kCatchState，MockKit 转到 m54264 kParameters（无 PC）。逐循环表见 [property-enumeration.md](property-enumeration.md#round-52-increment-iii-originalrecovery-event-correspondence)。
- 边界：局部 key 在 break 后 live-out 且耗尽边有非空 phi copies 仍以 kExit 拒绝，独立 key_break.abc 固定该边界；属性 key 的 zero/last/break live-out 已有差分。捕获 m524、handled advance、非空 staging 仍拒绝。Proxy/原型或枚举属性变化/Symbol 的 Ark 运行时验证缺口未关闭；不新增源语言前提。
- 证据：`/private/tmp/r52iii-build-delivery.log`、`r52iii-fixed-delivery.log`、`r52iii-targeted-delivery.log`、`r52iii-targeted-list.txt`、`r52iii-target-loops-delivery.log`、`r52iii-delivery-cohort.log`、`r52iii-node-check.log`；导出 `/private/tmp/r52iii-delivery-cohort/`。未 commit/push/stash；未跑留出集、全套测试或 RSS 基准。

## Round 52 increment II：生产 draft 与 TreeFlow（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 不变，0 状态变化，0 文本变化；for-in 测试 9/9。审查重点：preheader 私有 phi 初始化先于 native 语句（依赖 acquisition→first-next 证明），耗尽 copies 仅在唯一正常退出时后置，其余以 kExit 拒绝。

- 基线 `8cca4728`。新增 `ForInEmissionView`，只解释已验证 ControlPlan，不改节点、follow/decision 或 LoopId。生产 builder 发射赋值式 ForInStmt；枚举器、内部 next-result、成功边 key commit 分开，原始声明与普通 body/exit 保留。
- 异常对应按原始入口记录 PhysicalCatch / ForwardedExceptionRoute；逐入口普查后才消费转发路径，混合共享入口和非空 catch staging 保守拒绝。TreeFlow 从不可变输入独立重建 view、协议事件、scope、copy 与 exit 对应。
- 生产 builder 返回 unpublished draft；TreeFlow 成功后，公开入口以 `FunctionTreeError::kSemantics(9) > TreeObligation::kForInRecovery(15)` 拒绝。**没有 ConstructedFunction 包装或源码发布**；OriginalFlow/recovery 联合验证留到 III。
- 完整 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；39 项定向 **38/39**，唯一失败为已登记的 `tree_structure_test`。for-in 相关 **9/9**，含新增生产 draft/真实 fixture、view/异常/作用域/跳转变异、共享 key live-out、200/201/400/800 与精确预算边界。
- 两套对 `explore52/explore52s`：**497/620、534/620** 不变，**0 状态变化、0 文本漂移**；仅 core/assertContain/Filter/MockKit 四个目标诊断改为 recovery 门禁。六个循环的方法级 draft + TreeFlow 均通过；DataDriver 首拒绝仍是 m42717@153 的 getiterator；Filter 两循环共享首个 acquisition @28 的公开门禁。
- 证据：`/private/tmp/r52ii-build-full.log`、`r52ii-fixed.log`、`r52ii-targeted.log`、`r52ii-target-drafts.log`、`r52ii-final-cohort.log`；最终导出 `/private/tmp/r52ii-final-cohort/`。设计、限制见 [property-enumeration.md](property-enumeration.md#round-52-increment-ii-native-draft-and-treeflow-unpublished)。未 commit/push/stash，未运行留出集、全套测试或 RSS 基准；不宣称 engine-output Node 差分。

## Round 52 increment I：生产求值接入（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 不变，0 状态变化，0 文本变化；for-in 测试 7/7。

- 基线 `4674e981`。两个 phased 调用点通过共享 evaluation constructor 构造并验证 `ForInPlan` / `ForInEvents`；协议成员/use 索引区分 enumerator、next-result、done 和真实 key 用法。内部 copy/phi SCC 保留身份和原始输入记录，不分配源码符号；acquire/next 保持有序可抛出事件。normal-flow 源码准入未扩展。
- FunctionTree 在表达式/符号构造前独立复验，并以 `FunctionTreeError::kSemantics > TreeObligation::kForInCorrespondence` 在首个 acquisition 拒绝。尚未接入 TreeFlow/OriginalFlow/recovery 的 native-for-in 联合对应，不发布半验证树。
- 完整 keep-going 构建通过；固定集串行 **65/65**；37 项定向 **36/37**，唯一失败为既有 `tree_structure_test`。新增 `for_in_evaluation_test`、`for_in_evaluation_cli_test` 均通过，含 SCC/phi、协议 use/事件变异、200/201/400/800 与精确预算边界、两条 JSON 路径及 abc_semantic/manifest 一致性。
- 对 `explore51e/explore51es`：**497/620、534/620** 不变，**0 状态变化、0 文本变化**；仅 o32 的 core/assertContain/Filter/MockKit 四个 record 更新为新树拒绝。六个目标循环均通过方法级求值验证；DataDriver 仍先拒绝其他方法 m42717@153 的 getiterator，Filter 两循环共同由 m44469@28 的首个 acquisition 门禁表示。
- 设计和范围见 [property-enumeration.md](property-enumeration.md)。证据：`/private/tmp/r52-build-delivery.log`、`r52-fixed-delivery.log`、`r52-targeted-delivery.log`、`r52-target-loops.log`、`r52-delivery-cohort.log`；新导出在 `/private/tmp/r52-delivery-cohort/`。未 commit/push/stash；II/III 尚未实施。

## Round 51d：for-in 协议事件证据（cc 审查通过；生产接入待续）

- `for_in_events` 分开记录 acquisition、advance 的正常 Commit 与 not-done 边上的 key commit；验证器重新核对原始 phase、结果定义、异常出口与 done 两侧边。新增 `for_in_events_test`（伪造 Commit、替换结果、错配异常出口、反转 done 边、耗尽边写 key、遗漏/重复事件，200/201/400/800 规模与精确预算）。尚无生产消费者；生产接线草稿因联合验证未完成而撤回。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 不变，0 状态变化，0 文本变化；for-in 测试 5/5。

## Round 51c：ForInStmt 语法、打印与恢复骨架（cc 审查通过；生产接入待续）

- `ForInStmt` 分别持有 RHS、key、body，不引入源码枚举器；接入遍历、结构检查、break/continue 标签与 recovery 事件骨架（acquisition 一次、continue 回到 advance、exhaustion 不写 key）。打印赋值式 `for (key in object)`，保留原声明；`kPerIterationLet` 仍明确拒绝。尚未接入生产准入：advance 结果与源码 key 在 done 成功边上的提交对应、TreeFlow/OriginalFlow/recovery 的共同验证、捕获 key 的激活证明（m524：PC10 RHS 环境、PC39 逐迭代环境、PC47 初始化 key）。
- 新增 `for_in_tree_test`、`for_in_tree.mjs`（手工构造树的打印结果，不是 ABC 恢复差分）。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 不变，0 状态变化，0 文本变化；for-in 测试 4/4。

## Round 51b：for-in 协议证明与异常转发摘要（cc 审查通过；D/E 待续）

- 步骤 B/C：`ForInPlan` 经 SCC copy/phi 身份、自然循环和异常图支配，证明 acquisition 身份、闭合使用、每轮单次 advance、done 等价、key 使用与 acquisition 顺序，失败带固定大小的类型化 witness；`exception_forwarding` 是通用的异常转发摘要（所有正常路径无可观察效果地抛出同一 SSA 值到同一目的地），只由 ForInPlan 消费。新增 `for_in_plan_test`、`for_in_fixture_test`（真实 es2abc fixture）。
- 6 个循环都通过证明与证书复核，handler 都取得转发证据；尚未接入 ForInStmt 发射，公开首个拒绝不变。捕获 key 的 fixture 暂停在 `kAcquisitionOrder`（待 D 的激活证明）；handled advance 暂停在 `kCatchState`。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 不变，0 状态变化，0 文本变化；新测试 2/2。

## Round 51a：for-in 原始语义（cc 审查通过；B–E 待续）

- 只做设计中的步骤 A：提升 `PropertyIterator`/`NextPropertyName` 为有序、可能抛出、成功才提交的语义操作；新增独立的 `PropertyEnumerator` 内部值域与 `ValueEnumeration`，枚举器不能作为语言值或 Hole 输出，源码投影仍然拒绝。详见 property-enumeration.md（含 Node 无法验证的 Proxy/原型变动/Symbol-key 运行时缺口）。
- 5 个候选越过 unsupported-instruction：4 个停在 `EvaluationError::kUnsupportedOperation > kPlan`（待协议投影）；DataDriver 暴露另一方法 m42717@153 的 GETITERATOR。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；497/620、534/620 均不变，0 状态变化，0 文本变化；新测试 2/2。

## Round 50：严格属性操作（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 495 → **497/620**，`--language-source` 532 → **534/620**；0 回退，0 文本漂移。cc 核对 `super.changeIndex(index, useAnimation)` 与 `LEVEL = ({["0"]: 1 << 24, ...})` 的输出形态。

- 基线 `bdab7660`。新增严格 delete、私有对象初始化中的 indexed DefineField、
  保留 home object/current-this 身份的 super named read；normal/phased 共用类型化语义。
  无新增源语言前提；for-in/apply/iterator/sendable 仍不在本轮范围。
- 完整 keep-going 构建成功；固定集串行 **65/65**；新增/扩展 **9/9**；
  相关定向 **87/94**，失败为本页已登记的 7 个 literal 既有失败，未改断言。
- 对 `explore48/explore48s`：原 flags **497/620**、source flags **534/620**，各 +2；
  两套 **0 状态回退、0 文本漂移**。Constant 与 CustomAniamtionTabController 完成；
  core/MockKit 越过 delete 后分别停在 m21553/PC47、m54047/PC230 的 GETPROPITERATOR。
- 实现、测试、边界及日志见 [Round 50 results](round-50-results.md) 和
  [strict property operations](strict-property-operations.md)。未 commit/push/stash。

## Round 48：TreePrint 存活期账本（cc 审查通过）
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；原 flags 488 → **495/620**，`--language-source` 522 → **532/620**；0 回退，0 文本漂移；
  10 个新完成输出 `node --check` 全部通过，文件字节数与 Round 47 计数 sink 预测完全一致。o4 的 RSS 增长（约 12 → 31 MB）来自原本就计费的 flow_kinds 依赖数组：旧版在分配前被拒，现在能执行到。
  该数组源于 block × binding 的稠密事实格，属于既有 O(n²) 内的实现，另列为后续优化项，不阻塞本轮。

- 基线 `057aa5cb`。精确树身份与仍持有的 owner charge 证明借用；未知输入继续计费。
  verifier/enclosure 的缓冲销毁后才返还 scratch，保留仍存活的 scopes/input。
  同一打印动作先计数，再预付精确 B 字节输出并直接转移所有权；取消未使用最大输出的 5 倍预留。
  未提高 record/process/output/work 上限，未改打印动作、名字或声明。
- 完整 keep-going 构建成功；固定集串行 **65/65**；定向 **17/18**，仅已登记的
  `tree_structure_test` 失败。新增 ledger 测试及原 print-failure/CLI 三项 **3/3**。
- 对 `explore47/explore47s`：**495/620、532/620**（+7/+10），均 **0 回退、0 文本漂移**。
  10 个 source flags 目标全部 complete；旧 flags 三个捕获初始化拒绝保持原原因/位置。
- **不能宣称全部验收通过**：o4/7635 的生产 CLI RSS 从约 12 MB 增至 31 MB，原因是现在
  能执行原有 flow-kind 分析的 17,866,872 字节依赖分配；旧计数诊断同样约 31 MB。
  该解释不代替用户的生产 RSS 门槛。本轮未擅自扩展到 flow solver 优化，等待 cc 审查。
- 具体文件、测试、10 个目标的前后 CLI RSS 和证据日志见
  [Round 48 results](round-48-results.md)。未 commit/push/stash；未运行留出集、全套测试或全语料 RSS。

## Round 47：TreePrint 资源证据（cc 审查通过）

- 基线 `5f1f71de`，仅诊断；预算、输出预留、打印动作、错误枚举和资源分类不变。
  固定大小的 `TreePrintFailure` 保留下层真实收费、site、method/owner 和存在的来源位置；
  route/record-entry/manifest/`abc_semantic --record-source` 贯通。
- 新增只供测试与 CLI 的 `--record-print-budget`，用真实打印动作计数且不保存输出。
  10 个目标在 source flags 下均为 scratch 拒绝；旧 flags 下 7 个到达打印，另 3 个仍先因
  捕获初始化拒绝。计数源码为 10,708–40,091 字节；最大输出预留过大及借用/已销毁空间
  重复计费均有证据。本轮未修正，未提高 128 MiB / 1 GB 上限。
- 完整 keep-going 构建成功；固定集串行 **65/65**；新测试 **2/2**。额外定向组 **11/12**，
  `tree_structure_test` 的空函数 `$exit0` 文本断言失败；使用 HEAD 旧打印器、仅适配失败
  返回类型的对照也在同一断言失败。未修改断言，未将此称为完整旧检出构建或登记的 30 项之一。
- 对 `explore46/explore46s`：**488/620、522/620**，两套均 **0 状态变化、0 源码字节变化**；
  包括所有已发布 incomplete 源码。没有运行留出集、全套测试或 RSS；未 commit/push/stash。
- 完整收费/计数/树规模表、线性规模检查、验证日志及 Round 48 建议见
  [TreePrint budget evidence](tree-print-budgets.md)。账本 peak/retained 不等于 RSS。
- cc 独立审查：构建通过；固定集串行 65/65；配对样本逐字节相同；两组探索集 488/620、522/620，0 状态变化，0 文本变化；
  新测试 2/2。`tree_structure_test` 在会话起点 22e7423a 和 c329fd2d 的完整旧检出构建上同样 rc 134，属既有失败，已补入既有失败清单。

## Round 46：选择路线终点资格（cc 审查通过）

- 基线 `a83a8319`。5 个 `EvaluationObligation::kLogicalInput`“缺少 consumer”的根因是：融合路线延伸到出口证据不完整的下一个选择，路线失败被升级为整个 evaluation 的 ownership 拒绝。`selection_consumer` 给出类型化 consumer 结果与物化原因（UseId/keep-edge 证据）。路线只延伸到出口证据完整的选择，否则终止，保留原有 phi/临时值/控制表示；不捕获失败后重试；验证器独立重算路线边界。
- step 4（predicate + keep-edge 联合 consumer 准入）已撤回：它对所有顶层选择生效，导致已完成的 o8/65146 HardKeyUtils 回退（m65316 PC1871 TreeFlow kPlacement）。延后理由见 selection-consumers.md，将来须与树 truth-event 所有权一起设计。
- 结果：StyleUtils、isPromiseLike 完成（cc 核对 isPromiseLike 输出为 `return !!obj && isFunction_(obj.then)`）；o18 两个 TLS 页面转为 `CallReferenceError::kNotInline`（PC212）；o23 转为 TreePrint 资源限制。新增 `selection_consumer_test`、`selection_consumers.mjs`（42 次 Node 差分、8 种变异）。
- cc 独立审查：原 flags 486 → **488/620**，`--language-source` 520 → **522/620**；0 回退，0 文本漂移（HardKeyUtils 逐字节恢复）；固定集串行 65/65；配对样本逐字节相同；定向测试 5/5。

## Round 45：decision prefix 消费初始化 guard（cc 审查通过）

- 基线 `fa9dfbd9`。先贯通固定大小的 `EvaluationFailure` 义务与真实位置，保留最终
  失败尝试、资源分类和两条 JSON 路径；再让普通块和 decision prefix 共用 disposition。
  7 个 T 目标均经实际诊断确认是 `kCellGuard`，只生成边界 anchor；真实 throwing
  `kGuardedCellRead` 仍拒绝，未改声明、控制边界或 catch staging。
- 完整 keep-going 构建成功；串行固定集 **65/65**。最终探索比较为 **486/620**、
  **520/620**，对 `explore44/explore44s` 均为 **0 回退、0 文本漂移**。
- 审查前定向 **44/56**：10 个已登记的既有失败，另两项是过期的 ExternalRoot 期望和
  不适用的 finally-throw 源码 oracle。cc 核实 ABC 的内联 finally 仍在保护区间内：
  m473 PC170 → H247，PC325 → H337，PC377 → caller；重复 finally 轨迹忠实于字节码，
  **不是引擎缺陷**。现仅该模式改用完整的 ABC handler 轨迹期望，其他模式继续源代码差分；
  o5/28303 更新为 m28799 PC677 的真实 unsupported-instruction 原因链。生产代码不变。
- 审查修订后定向 **8/8**；22 次源码 oracle、2 次 ABC handler 严格期望和 6 个变异全部通过。
  本次固定集重跑 **64/65**，仅 rich-text worker 调用失败（stderr 空）；不改代码单独重跑
  **1/1 通过**，耗时 13.76 秒。此前的完整 65/65 仍是前一轮运行结果，不混记为本次全绿。
- 新 IR/规模/预算/JSON/CLI 定位测试通过。7 个 T 与 8 个 E 的逐项结果、完整定向名单
  及日志见 [Round 45 证据](round-45-results.md)。未提交、未运行留出集或 RSS。
- cc 独立审查：完整构建通过；固定集串行 **65/65**；配对样本逐字节相同；原 flags 486/620 不变，
  `--language-source` 517 → **520/620**（新完成 o19 AudioInputDeviceManagement、
  AudioInputDeviceSwitcher、AudioOutputDeviceSwitcher）；两组 0 回退、0 文本漂移；新增与修订的定向测试 7/7。

## Round 44：checked capture 调用参数（已提交 fa9dfbd9）

- 基线 `6f1138a7`。仅从未满足的成员引用义务启动组合；checked read 保留
  read 的值身份和 guard 的异常身份，仍为 ordered/MayThrow，不能降为 kCellGuard。
  原始 guarded 证明、家族需求格、声明/activation 与无 guard 的访问准入不变。
- 独立验证覆盖完整原子事件及唯一外部消费，再发布 composition mask；tree/recovery
  保留 read Before、guard success Commit 和异常映射。新增 catch staging 仍拒绝，
  `GuardedCallError` 携带 call/read/guard/use 与原始/工作 PC，经两条失败输出路径保留。
- 完整 keep-going 构建成功。`ctest --preset source-regression` 首次 64/65，rich-text
  worker 调用失败（stderr 为空；该调用配置了 60 秒 timeout）；独立重跑通过，随后
  `ctest --preset source-regression -j 1` **65/65**。定向 59 项 **50/59**，9 个失败
  全在下方既有清单中；新增 guarded_call / guarded_calls_cli 均通过。receipt、两条
  manifest 路径与原因链测试通过。日志在 `/private/tmp/r44-*.log`。
- 对 `explore43/explore43s` 的最终逐 record 比较：旧 flags **486/620**（+1，
  o16/8916 FindAndListenAudioOutputDevice），source **517/620**；两组 **0 回退、
  0 已完成文本漂移**。结果目录 `/private/tmp/r44-final-cohort/`。
- 三个主候选 o19/7617、22760、35025 都越过原 CALL 拒绝，下一层分别为 stop
  方法 7958、23270、35440 的 `kOwnership > kExpressionOwnership`，原始/工作
  PC 88/85。旧 flags 旁侧 o32/49116 则到达 method 49302 的
  `kControl > kDecisionPrefix`，PC 347/342。未把解除首错计为 record 完成。
- 设计与验证边界见 [guarded-captures.md §11](guarded-captures.md#11-checked-capture-arguments-round-44)。
  未运行留出集、全套测试或 RSS 基准；没有提交。

## Round 42：拒绝义务与位置（工作区完成，未提交）

- 基线 `1c8dee55`。只增加诊断：FunctionTree 的义务、实际下层 verifier 原因，
  可选强类型位置及原始/工作 PC；DeferredCell 的真实 creator、child occurrence、
  allocation/store 与 ExternalRoot/PhasedParent/Placement/Binding 子原因。
- `PhasedMethodError::kInput` 保留 ExceptionFlow 的实际失败 alternative；LruCache
  的空链已定位为 `RecordModuleKindError::kShared`。两个 SemanticProof PC 属于
  initializer 方法 5040/8556，分别为真实 PC 12/13，旧外层方法归属已修正。
- route、record-entry 和 `abc_semantic --record-source` 共享 JSON witness；缺失 PC
  不再发布成 0。机制和边界见 [failure-evidence.md](failure-evidence.md)。
- `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；相关
  定向组 **27/27**；诊断组 **5/5**（与定向组重叠，非额外五项）。新测试覆盖全部
  义务、零/缺失/归一化/synthetic 位置、资源分类、两条 JSON 路径、三个 phased
  input alternative，以及六个真实 ABC 拒绝的 CLI/manifest 一致性。
- 探索对 `explore40/explore40s`：旧 flags **479/620**、source **511/620**；全部
  record 的 status/domain/外层 error/class/reason 无变化，**0** 状态回退或增益、
  **0** 文本漂移。没有运行留出集、全套测试或 RSS 基准。
- 首拒绝完整分布与逐 record 新位置见 [round-42-refusals.md](round-42-refusals.md)。
  没有把相同的义务枚举当作已证明同一根因；整体验证仍可合法地没有局部 PC。

## Round 37：调用实参中的赋值表达式（待 cc 审查，未提交）

- 基于 `c7e4fc1f`。`CallPlanFailure` 区分非属性 callee 与属性未内联，保留 call/property
  OpId、placement/temporary、失败方法及原始/工作 PC；route 和 record-program 两种
  失败出口均带诊断，资源分类不变。
- 新增独立 assignment occurrence 证据，以同一 SSA 值的一次 store / 一次 argument
  观察证明成功写入后的值身份；原 IR 的 store 无结果语义不变。normal/phased 的
  效果顺序、reference/key/RHS、catch 和独立树验证贯通，打印复用 AssignmentExpr。
  设计、逐 record 诊断和边界见 [call-references.md §6](call-references.md#6-round-37赋值表达式作为调用实参2026-10-13)。
- o13 的 MultitonAbility、SingletonAbility、SpecifiedAbility、SpecifiedFirstAbility、
  SpecifiedSecondAbility 均 complete，Node 语法检查通过。o36 ModeComponent 的赋值
  投影成立，但共享目标读取仍需快照，callee 区间不能接续；仍以 `kNotInline` 拒绝。
  仅单独导出所需 ABC；没有运行探索集或留出集。
- 构建 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；
  call/member/assignment/property 加求值、phase 与诊断定向组串行 **42/42**。
  新 IR 测试覆盖伪造值身份/placement/顺序、catch 快照、copy、规模及预算边界；
  四个完整 fixture 在两种 flags 下与 Node 源码 oracle 的轨迹一致，另有 computed
  行内 key + literal RHS 的保守拒绝 fixture。命令及 SHA256 见 fixture README。
- 剩余边界：额外 RHS 观察、immediate operand、computed key 的不明转换顺序、
  需要新 catch staging 的移动均不放宽；现有 taken-jump 走廊限制也未扩展。
  可选投影失败至多退回一次；分割的工作额度保守计费，cc 应审查其预算影响。
- 下方 30 个既有失败的期望未更改；涉及旧 CallPlanError variant 的测试仅机械迁移
  为 CallPlanFailure 访问。全套测试和 RSS 基准继续暂停。

## Round 36：phased 可达性投影（待 cc 审查，未提交）

- 基于 `03b1681b`，从不可变 ExceptionFlow 的 normal/exception 后继证明可达性；
  保留死 Before/Commit/Catch 的身份与来源，去除其工作图边、操作效果和活跃定义。
  独立导入验证、异常区域/控制和来源对应已贯通。不是 return/NOP 模板。
- `kImport` 保留 `ValueImportError` 叶子原因；回执区分失败方法、原始/工作 PC 与父创建位置。
  资源/工作预算分类保持不变。设计、边界与逐 record 结果见
  [phased-reachability.md](phased-reachability.md)。
- 构建 `cmake --build build/regression -j 6 -- -k` 成功；固定集串行 **65/65**；
  直接相关 7 项 **8/8**。phase/exception/source 等定向串行批次 **293/324**：
  指定的 7 个 literal 和 2 个 generator 失败前后不变；额外 21 项在 `/private/tmp`
  从精确基线 `03b1681b` 构建的工具上逐项复现。community graph 两次 worker 失败，
  第三次带进程错误诊断的串行复跑通过；前两次错误未报告退出原因，不断言为超时。
- 授权的 11 个 record 全部越过旧 import 门禁：4 complete（Node 语法检查通过），
  7 个暴露下一层类型化原因。没有运行探索集、留出集、全套测试或 RSS 基准。
- 仍有保守边界：完全不可达的 handler 可导入，但对应空 try 包装的消除尚未实现，
  exception control 可继续拒绝。新 Node fixture 覆盖正常/异常/finally 轨迹；
  编译器对 return-in-try + throwing-finally 的差异已在 fixture README 单独记录。

## 架构事实

- **只有一条源码路线**：基于 pass 的 value-tree 路线。2026-10-12 按用户指令删除了旧方案，分两步：
  1. **文件级**：删除 legacy（`WriteRecordProgram`）与 shared（`BuildEntrySource→SourceAst→PrintSourceAst`）
     两套 writer，以及只为它们服务的分析模块。依据是对 13 个生产 CLI 做链接器 `-dead_strip -map`
     符号级可达性分析，迭代至不动点。
  2. **声明与分支级**：按 Codex 第三轮审查继续删除残留，包括 `EnvironmentEscape` 及
     `RegisterValueFlow::BuildWithLexicals` 词法分支、spread-field 证明声明、`ModuleExports` 的
     旧 writer 与初始化状态、`GlobalScope` 的模块槽字段、`RecordModuleInitialization`，以及
     `ReadRecordModule` 和 `CreationExpansion` 指针。
- **入口**：`abc_structure --value-source` → `BuildRecordSource` → `BuildRecordTree` →
  FunctionTree 函数族 → `TreePrinter`。双路线概念已全部删除。
- **输出格式**：路线回执 schema 先升为 4，第七轮审查修复后升为 5。manifest schema 升为 2：失败记录改用显式的
  `source_failure_domain`（`record_program` 或 `route_refusal`），不再输出随 variant 布局
  变化的 `shared_failure_variant`。
- **CLI 选项**：`abc_structure` 只接受“仅结构”和 `--value-source` 两种模式，`--source` 与
  `--shared-source` 视为用法错误。`abc_semantic` 的所有源码形式都走 value-tree；
  `--all-records`、`--exception-flow/-template`、`--record-value-slice`、`--class-source`
  已删除。`abc_source_probe` 已删除。
- **资源**：所有 CLI（`abc_scan`、`abc_structure`、`abc_semantic`、各阶段验证器）共用
  `tools/process_limit.h`。
  - Linux 把 `RLIMIT_AS` 软限额设为“继承值与 1,000,000,000 字节中的较小者”，这是地址空间
    限制，不是 RSS 限制。
  - macOS 不设限，报告 `process_limit.established=false`。
  - 限额设置失败时输出结构化诊断：`{"error":"process_limit",...}`。
  - `abc_structure`、`abc_scan` 和各阶段验证器在报告里写入资源字段。`abc_semantic` 保持
    各视图原有的输出通道和退出码，并附上 `process_limit`、`address_space_limit_bytes`、
    `peak_rss_bytes`：
    - 单对象视图的 stdout 结果：并入该 JSON 对象。退出码可以非 0，例如源码片段视图。
    - stderr 错误诊断：并入错误对象。
    - 流式的 `--instructions`：在末尾追加一行资源报告。
    - 参数校验发生在限额建立之前，所以参数错误不带这些字段。
    - 结果捕获失败或结果不是 JSON 时，报告输出错误（`kOutput`），不会发布部分结果。
  - `ru_maxrss` 按平台换算单位（Linux 为 KiB，macOS 为字节）。
  - 1 GB 整进程合同仍未完成。
- **失败遥测（S2）**：`RouteFailure` 与 `RecordProgramFailure` 都带有有界的类型化原因链
  `FailureCauseChain`，按“外层 → 叶子”排列，每项为 `{domain, value}`。domain 是编译器推导的
  枚举类型名，只作为序列化标签。
  - manifest 中写为 `causes`/`source_causes`，manifest 头部还记录 `abc_version`；致命的 record
    失败会在 stderr 输出它的原因链。路由回执的 schema 升为 5，原因链可以往返序列化。
  - 原因链满 8 项时保留前 7 个外层原因，最后一格始终是真实叶子，并标记 `truncated`。
  - `tools/abc_capability` 流式汇总一批导出，并按叶子原因输出帕累托排序。
    - 模块分类独立于恢复结果：根据每个 record 的结构元数据判定，元数据缺失时计为
      `module_unknown`。
    - 没有 `source_status` 的 record 也计入 `module_unknown`，并分别计数：结构失败计为
      `structure_failed`（其类型化叶子进入帕累托），其余计为 `unknown_status`。不会默认为“无模块”。
    - 拒绝非 value-source 视图的 manifest（计为 `view_mismatch`），整文件失败单独计数。
- **record 失败隔离（S3）**：进程级故障只依据带外信号判定，不依据各阶段如何折叠错误码。
  有三种带外信号，都会在以下位置复查：每个 record 前后（包括提前结束的分支）、每个整文件
  索引之后、导出末尾。
  - **真实分配失败**：由 `std::new_handler` 观测（`tools/process_limit.h`），是粘滞信号。
  - **输入读失败**：`corpus::AbcFile::ReadFailed()`，也是粘滞信号。所有输入读取都经过
    `ReadAt`，短读或读错误都会置位；越界属于格式错误，不置位。
  - **输入变更**：`CheckUnchanged`。
  
  只要出现其中任何一种，导出就失败，不论该 record 的结果是什么类型。错误码本身不决定致命性：
  各阶段会把无关错误折叠进 `kRead`/`kWrite`（例如名称字符串格式错误折叠为 `kRead`），所以
  record 级只剩入口捕获的 `kAllocationFailure` 一种按错误码判为致命；模块上下文失败也按
  record 隔离。
  
  真实输出文件的 I/O 失败在写文件处判定，同样致命，包括以下几种：
  - 结构写入器目标缓冲的短写：单独记录，优先于同一 record 之后出现的结构错误；输出配额
    耗尽不会触及目标流。
  - 关闭时才暴露的刷新失败。
  - 撤回部分产物时删除失败。
  
  没有出现进程级故障时，失败按 record 隔离：
  - 资源类失败（`kResourceLimit`、`kMemoryLimit` 类 route refusal）视为该 record 自身预算耗尽，
    与 `kRecordBudget`、`kOutputLimit` 一样只隔离该 record。
  - 整文件索引（方法角色、函数/类创建点）失败，或源码路径规划超出预算时，每个 record 记为
    带原因链的 `kFileIndex` 失败。
  - 源码路径按 record 规划（`structure::PlanRecordSourcePathSet`）。身份证据不可读、编码超限、
    大小写折叠后冲突，都只影响相关 record：冲突组的每个成员都拒绝，以免由顺序决定胜者。这些
    record 记为 `kSourcePath`，其余 record 照常恢复源码。
  - 单个 record 的归档路径失败或结构写入失败，在 manifest 中记为类型化的 `structure_failure`，
    不发布该 record 的文件。
- **版本能力（S4）**：`include/abcd/abc/profile_capabilities.h` 是集中的能力表，列为
  container_decoding、pinned_runtime_semantics、literal_arrays_in_header，并附锁定运行时的出处。
  语义层门禁统一查询该表。
  - 24.0.0.0 已开放：锁定解释器只按 opcode 分派，相同 opcode 在 13.0.1 与 24.0 语义一致。
  - 9 和 1102 仍可解码，但语义恢复未准入（类型化 `kProfile`）。
- **本轮新增的通用语义规则**（均与样本无关，附出处，见源码注释）：
  - **透明重抛区域**：同时满足两个条件时，整体擦除方法内的 try 区域
    （`analysis/transparent_rethrow.h`），出处是 es2panda 的 `AddCatchBlockForImplicitSuperCallChecks`：
    - 所有处理器的入口都是 `THROW`；
    - 没有任何 try 区域覆盖处理器 PC，因此重抛必然离开方法。自循环、互相重抛的情形都保留不擦。
  - **`CALLTHIS*WITHNAME` 按 `CALLTHIS*` 提升**：锁定解释器只在不可调用的 `TypeError` 文本中
    使用该名字。
  - **方法角色索引遍历嵌套 literal array**：24.0 会生成嵌套形式。遍历在入队时去重，环和共享
    子数组只访问一次。当前 literal 的条目容量在其存活期间一直计入预算，新节点和队列扩容也先
    计入预算，所以峰值是这些项的总和，受预算约束。
- **规模**：生产代码（`src`、`include`、`tools`）净删约 2.9 万行；`src/source` 从 543 个文件、
  83,859 行降至约 380 个文件、约 6.2 万行。

## 本轮验证证据（主检出 `build/regression`，macOS）

| 项目 | 结果 |
|---|---|
| 固定五份的 value-tree 产物，`f0028f54` 与 `7b2491b7` 两套二进制对照，覆盖默认合同和 numeric+constructors 合同 | 源码逐字节一致；manifest 只差在删除的 `legacy_writer_used` 字段。之后 manifest 升为 schema 2，失败记录的字段也随之改变 |
| 全量构建 `make -k all` | 0 错误 |
| Codex 复审（gpt-6-astra，xhigh） | 第七到第九轮共提出 13 项阻断问题，均已修复；第十轮（`9e79196f`）结论为 **APPROVE**。其两条非阻断建议已采纳：延迟短写的测试，以及其余 record 源码逐字节不变、目标叶子为 `kBadString` 的断言 |
| 固定 65 项（`ctest --preset source-regression`，第九轮审查修复后） | **65/65，85.12s** |
| 固定五份，numeric+constructors 合同 | 106/106 完整，与之前一致 |
| 审查修复相关的 16 项定向测试（含新增的 `record_failure_json_test`） | 16/16 通过；`historical_record_source_test` 由原有失败转为通过 |
| 第九轮审查修复后的定向回归（218 项，`-j3`，window 与 community 单独运行） | 204 通过，失败的只有下行 14 项原有失败；window、community 单独运行通过 |
| `record_isolation_cli_test`（新增）：把 Immersive 中一个 record 的 scope 名称字符串改成非法 MUTF-8，并重算校验和 | 导出成功；只有该 record 失败，带 `MetadataError` 原因链，其余 record 结果不变。修复前，整个导出会因 `kRead` 中止 |
| 相对 `f0028f54` 改动过的全部测试，加本轮新增测试 | 除下行所列原有失败外均通过，详见 [测试台账](2026-10-12-legacy-test-ledger.md) |
| 构建核对更正（Codex 第十四轮 R1） | 此前用 `cmake --build … -k` 核对“全量构建无错误”，但 `-k` 并没有传给 make，构建在第一个错误处就停了。`5836d200` 与 `6130717d` 的错误类型封装因此漏改了 11 个测试和诊断翻译单元，以及排除构建的 `exception_candidates`。这些已修复，并按正确方式重新核对：`cmake --build build/regression -j 6 -- -k` 无错误，排除构建的目标也逐个单独构建。另外，排除构建的 `iterator_candidates` 在 HEAD 上同样无法构建（引用已删除的 `abcd/analysis/first_for_in.h`），属于原有问题，待清理 |
| 长期失败测试的清理（2026-10-13） | 原有 14 项与新发现的 4 项逐一排查，其中 16 项是测试期望过时，已按现行表示更新，语义 oracle 与变异检测均保留：零宽省略边界、`let` 声明初始化、冗余括号、`for` 形式的循环、改为恢复的 getter 情形、名字预留。位置 JSON 新增 `"extent": "boundary"`，暴露打印器的省略边界判定。删除了孤立的 `iterator_candidates`（已登记台账）。仅剩 `file_generator_return(_loop)_source_test` 两项是真实的引擎缺口（generator yield/return 选择的 draft 失败） |
| 当前原有失败 | 仅 `file_generator_return_source_test`、`file_generator_return_loop_source_test`。固定 65 项全部通过；定向 226 项中只有这 2 项失败 |
| generator 两项失败的定位（2026-10-13） | 属于 algorithms.md「402 return-selection fixture 耗尽累计 64MiB 准入」的已登记缺口，不是语义错误。`--yield-return-select-many-json` 在 count=200 时 family 阶段已占 46,964,410 字节（5247 个表达式），打印剩余约 18 MB 时 `PrepareSourceVariables` 的 binding 规划失败。`--yield-return-loop-override-json` 在 count=402（9705 个表达式）时打印剩余 42.8 MB，而 count=200（4857 个表达式）的规划峰值为 23.1 MB。flow 规模是线性的（事件容量 16K→32K），峰值约等于当前与试验两份完整 `RecoveryProjection`，再加上当前 revision 的 liveness、demand、constants 缓存。已验证无效并撤回的方案：`FlowBuilder::Append` 扩容后退还旧缓冲；`RecoveryScratch` 在释放时退还额度。两者对峰值的影响都小于 0.5%。可行方向是在构建试验投影前按 RequiredFacts 淘汰当前派生缓存，或降低单个 flow 的常数。这属于暂停中的计费重设计，未实施 |
| phased 成员调用的两处语义修正（2026-10-13） | phased 的 `CanFuse` 按共享求值形状判定“封闭纯值”（无输入、无效果、不抛出），让它越过类型列表（第一版把 `ValueGlobalObject` 标为 `kPure`，被 Codex 第十九轮 R1 指出会让 `{g: globalThis}` 的 literal 初始化回退，已撤回，并新增回归 fixture `realmlit`）。选择调用接受 `kPhiInput` 消费者作为执行根。见 call-references.md §5.3。新增 6 个 phased 完整 fixture 和 `realmlit`（Node 日志逐条相等，并做变异检测），以及 1 个拒绝 fixture `phconcat`。Codex 第二十轮 APPROVE（876a6094）。非阻断待办：补 IR 级测试，覆盖 unknown／initialized 的 `FrameThis`、带分配效果的 `RestArguments`、伪造 inline 结果被 verifier 拒绝、phi-input 消费者＋选择＋catch staging 的组合；`realmlit` 补 phased 数组。`window_navigation_graph_source_test` 曾在一次串行批跑中失败一次，单独重跑和整组重跑都通过，判定为负载下的偶发失败。固定集 65/65；定向集只剩两项 generator 已知失败；探索集仍为 461/620，逐条记录的状态和源码文本都没有变化（语料中剩余 17 个 `CallPlanError::kReference` 都属于 §5.2 的 Binary 串接形态）。旁路发现：catch `code_size=0` 是合法输入，但目前报 `kHandlerShape`，尚未修复 |
| 跨已提交选择的 phased 组合（2026-10-13） | 共享有序事件证明 `phase_composition.{h,cc}`，按 Codex 第二十一轮共识实施（见 call-references.md §5.4）：已提交选择是外层的原子事件，沿实际正常路径反向逐项匹配，并对被移动的抛出点做 catch 普查；builder 整棵提交或整棵撤销，选择证明除 execution 外必须不变；verifier 独立重证登记的组合。新增 `phase_composition_test`（IR 反例与伪造计划），`call_references_cli_test` 新增 8 个完整类和 2 个拒绝类。固定集 65/65；定向集只剩两项 generator 已知失败；重型组 9/9。探索集 461 → **467/620**，`CallPlanError::kReference` 从 17 降到 11；新完成 6 个 record（o12 的 operations/*），没有任何回退，其他记录的源码文本也没有变化。第二版（Codex 第二十二轮 R1–R3）：改为自底向上逐边证明，线性复杂度；所有成员边重验 `Fusable`；工作区预先计费。未登记的根会沿已有边撤回整棵树中的新边。仍为 467/620，相对第一版没有状态变化；唯一的文本差异是 o32 中临时变量编号整体减一。第三版（第二十三轮）补上失败根的清理闭包，`Next` 改为索引加记忆化；**Codex 第二十四轮 APPROVE（2e601f79）**。非阻断待办：把入口缓存的对照检查固化为 IR 单测；按共识拆分选择验证器；支持嵌套选择、literal、模块与对象操作数 |
| LanguageSourceV1 契约与捕获读取的源语言 TDZ（2026-10-13） | 用户于 2026-10-13 批准四项源语言前提（见 language-source.md）：捕获读取 TDZ、派生类字段、惰性导入、数组展开。新契约 `kLanguageSourceV1`（`--language-source`）在 numeric 加 constructors 的基础上逐项加入这些前提，默认契约和已有 opt-in 都不变。第一项已实现：父函数的 `Rebase` 在该前提下对 Language 需求采用延迟声明，`Deferred()` 接受该前提下的 Language 绑定。新增 `language_source_cli_test`：加 `--language-source` 时完整恢复且 Node 结果相等，不加时按原因链拒绝。探索集：原 flags 仍为 467/620，状态和文本都无变化；`--language-source` 为 **478/620**（+11），没有回退。目标组 24 个 record 中：11 个完成；4 个仍为 Guarded 或已有 store 不支配的情形；6 个暴露出 phased 导入缺口（`PhasedMethodError::kImport`）。另记：导出函数在数组字面量中被调用时报 `EvaluationError::kUnsupportedOperation`，与本契约无关，属于既有缺口。`window_navigation_graph_source_test` 在负载下偶发失败，单独重跑通过 |
| 源语言 TDZ：R1–R3 修订与 Round A（2026-10-13） | 第一次按新工作模式交付：cc 负责方向与审查，Codex 负责实现。根据 Codex 第二十五轮 R1–R3：新增 `CaptureDomain::kSourceAccess`，只用于不在子函数自身 handler 覆盖范围内的访问；经用户批准，前提从读取扩展到写入；契约名称表由枚举生成，往返测试覆盖全部枚举值。Round A（Codex 第二十六轮方案，第二十七轮实现）：phased 中间函数也通过 working environment 映射后代需求，映射失败时报类型化错误；新增类型化格 `JoinCaptureRequirement`（Guarded < SourceAccess < Language，Defined 独立且严格）；新增 `family_cells_test`。cc 审查结论：原 flags 下 467/620，与基线逐 record 一致，文本无变化；`--language-source` 下 **474/620**（+7），没有回退；固定集 65/65。定向测试中 navigation_graph、push_graph、window_navigation 在 -j6 下失败，串行重跑全部通过，属于负载敏感。真实页面 5 个中有 4 个完成；`InputDeviceRoutingSwitching` 含有带用户 try 的 async 访问，留给 Round B（类型化 TDZ 抛出事件投影） |
| 派生构造器帧转发的显式投影（2026-10-13） | LanguageSourceV1 的第二项前提。方案由 Codex 第二十八轮提出，第二十九轮实现，cc 审查。新增 `ConstructorForwarding()` 谓词；新增 `constructor_forwarding.{h,cc}`：在原 SSA 上做帧身份格传播，在 normal CFG 上用四态数据流证明每条正常返回路径恰好转发一次，并证明转发前帧未被改写，失败原因都是类型化的。物理参数与源码参数类型化分离，合成私有 rest 绑定，输出 `constructor(...rest) { super(...rest); ... }`，字段写入保持 [[Set]]。纯转发构造器仍为 implicit，新旧契约下文本逐字相同。新增 `constructor_forwarding_test`（IR，含伪造与规模测试）和 `constructor_forwarding_cli_test`（480 个 Node 差分场景，检出 6 种变异）。cc 审查结论：原 flags 下 467/620，逐 record 不变；`--language-source` 下 **481/620**（+7），没有回退，也没有文本漂移；固定集 65/65。16 个派生 record 中 7 个完成，其余 9 个停在后续缺口（CallPlan 5、SemanticError 2、EvaluationError 1、仍为投影拒绝 1）。community_ability_graph 和 window_navigation_graph 失败的原因是 worker 超时（ETIMEDOUT/SIGTERM），当时机器上运行着 DevEco 和两个模拟器。cc 用 Round A 之前的构建（1fabf894）做了对照：Immersive 与 MultiCommunity 的输出逐字节相同，与本改动无关 |
| 惰性导入输出为 ArkTS `import lazy`（2026-10-13） | LanguageSourceV1 的第三项前提。用户裁决：保留首次访问才初始化的时机，输出 ArkTS 的 `import lazy`，不改成普通静态 import。方案由 Codex 第三十轮提出，第三十一轮实现，cc 审查。新增谓词 `LazyImports()` 与 `ArraySpreads()`（后者只有谓词，尚未实现）。解析 request-phase 表，得到类型化的 eager/lazy 信息，畸形表报类型化错误；lazy 读取保留为可能执行模块代码、可能抛出的事件，且 acc 只在成功时提交；slot→request→binding、加载方式和契约都由独立验证复核。含 lazy 请求的 record 输出为 `.ets`，manifest 标记 `source_language: "arkts"`。旧契约下 lazy 请求一律拒绝。新增 `lazy_module_test` 与 `lazy_import_cli_test`（Node 差分会把 `lazy` 机械删除后执行，只验证值与 live binding；README 写明了这一局限）。cc 审查结论：原 flags 下 467/620，逐 record 不变；`--language-source` 下 **492/620**（+11），没有回退，也没有文本漂移；固定集 65/65。Immersive 与 MultiCommunity 的输出与上一轮逐字节相同。12 个 lazy record 中 11 个完成，1 个转为 EvaluationError=2 |
| 数组展开：原始语义增量（2026-10-13） | LanguageSourceV1 第四项的第一步（Codex 第三十二轮）。新增类型化的 `ArraySpread` / `ValueArraySpread`：三个输入角色为 destination、index、source；结果是成功后的 cursor；建模抛出前的效果，acc 只在 Commit 时写入；不能按纯操作删除。源码投影仍然拒绝，私有数组构造证明与 `[...x]` 树表示留待下一轮。cursor 的 int32 回绕需要超过 2^31（约二十一亿）个元素，已由既有的资源前提（`ResourceFailures()==kExcluded`）覆盖，不需要证明上界。cc 审查结论：两种 flags 下探索集逐 record 状态与文本均无变化（467 / 492）；固定集 65/65。另外发现 7 个与 literal 相关的测试失败（literal_construct、mixed_literal、phased_literal、literal_closure_source、unguarded_literal_closure_source、derived_literal_receiver_source、unguarded_derived_literal_receiver_source），它们不在定向集中；在会话起点 22e7423a 上同样失败，属于既有失败，已列入待办 |
| 数组展开：私有数组构造证明与 `[...x]` 投影（2026-10-13） | Codex 第三十三轮，cc 审查。新增 `array_initialization.{h,cc}`：用公共 SSA identity、支配可用性和全路径效果顺序，证明目标是私有数组，以及 cursor（直接得到，或由 length 重建）、混排元素的 `stownbyvalue`、执行次数和顺序。新增 `ArrayExpr` / `ArrayElement`；spread 是独立的有序可抛出 action；无 spread 的数组保持原表示。新增 `array_initialization_test`、`array_phase_test`、`array_spread.mjs`（Node 源语言差分，已登记批准的差异）。cc 审查结论：两种 flags 下探索集都没有回退，也没有文本变化（467 / 492）；Immersive 与 MultiCommunity 输出逐字节相同；固定集 65/65（一次负载下的偶发失败经重跑通过）。语料暂无新增完成：真实的 spread record 都在 allocation 之后才求值 RHS 子树，第一增量对此以 `kOrder` 保守拒绝，下一轮实现组合。7 个既有 literal 测试失败的情况不变 |
| 数组构造：allocation 之后求值的 RHS 组合（2026-10-13） | Codex 第三十四轮，cc 审查。逐 record 诊断：5 个 spread record 在 allocation 与 spread 之间都有模块读取或捕获 cell 读取，以及 getter/调用子树。新增晚求值 RHS 的唯一消费者与 guard 证书：复用求值形状、SSA identity、可用性和 `BuildEffectOrder`，检查“前一提交 → RHS 事件 → 当前提交”的精确顺序，并由独立验证重算证书；后续融合不会重新吸收这些子树。新增类型化拒绝原因 kOperand、kSharedOperand、kCatchStaging。cc 审查结论：原 flags 下 467/620，逐 record 不变；`--language-source` 下 **497/620**（+5，正是这 5 个 record），没有回退，也没有文本漂移；固定集 65/65；Immersive 与 MultiCommunity 输出逐字节相同；7 个既有 literal 失败不变 |
| phased 导入的通用可达性投影（2026-10-13） | 方案由 Codex 第三十五轮诊断并排序，第三十六轮实现，cc 审查。从 ExceptionFlow 入口遍历 normal 与 exception 后继，分别标记 Before、Commit、Catch 的可达性；不可达阶段只保留来源记录（`UnreachableInstruction`），不导入效果、读取、定义或异常出口；独立验证从不可变输入重算可达性；`inactive_commits` 推广为 `inactive_phases`，exception plan、control、topology 只消费活跃边。kImport 现在保留叶子原因（ValueImportFailure 的 kind 与 pc）、失败方法，以及原始 PC 和工作 PC，创建位置另行记录。新增 `phased_reachability_cli_test`（Node 差分）。cc 审查结论：**原 flags 下 471/620（+4），`--language-source` 下 501/620（+4）**，都没有回退，也没有文本漂移；固定集 65/65；配对样本输出逐字节相同。11 个 kImport record 中 4 个完成，7 个暴露出下一层原因（控制、捕获初始化、发射）|
| 赋值表达式作为调用实参（2026-10-13） | Codex 第三十七轮，cc 审查。第一步补定位证据：`CallPlanFailure` 区分 kNotProperty 与 kNotInline，并携带调用与属性的 OpId、原始 PC 和工作 PC、placement 与 temporary reason，经回执和 manifest 可见。6 个候选 record 的首个拒绝点都是 kNotInline；5 个 Ability record 的根因是同一 SSA 值先被属性写入再作为实参，而原始 store 没有结果。新增 `assignment_values`：按 alias 解析后的 SSA identity 建立 store→argument 的映射，在 normal 与 phased 路径上共同验证 target/key、RHS、写入和参数结果的顺序，写入保持 [[Set]]，复用 `AssignmentExpr`。ModeComponent 的投影已成立，但仍因共享目标读取需要快照而拒绝。新增 `assignment_values_test` 与 `assignment_arguments.mjs`（Node 差分）。cc 审查结论：原 flags 下 471/620，不变；`--language-source` 下 **506/620**（+5），没有回退，也没有文本漂移；固定集 65/65；配对样本输出逐字节相同 |
| phased 受保护捕获读取（2026-10-14） | Codex 第三十八轮，cc 审查。12 个 record 的首个拒绝点相同，都是 `CaptureCellError::kInput > CaptureError::kScope > ScopeError::kInitialization`：父函数先创建闭包，后初始化 cell，而子函数的读取带有原始 named hole-check。缺口在于 phased 输入缺少逐访问的 guarded 证明，下游又把 guard 当作不会抛出的 initialized 检查。新增 `capture_occurrence`，失败回执携带 ordinal、cell、请求的 domain、子方法原始/工作 PC。新增 `analysis/guarded_reads`：用 SSA identity、支配关系和有序事件证明 load 与 guard 的身份、guard 前没有可观察事件、成功值使用及异常出口对应，不依赖邻接模板。仅对有证据且绑定到 deferred cell 的 occurrence 降为 Guarded；新增 `kGuardedCellRead` 事件类别，与非抛出的 `kCellGuard` 分开，不允许 phase composition 吸收，recovery 独立重算证据。需求格、未保护访问和异常父函数准入不变。错误消息边界：es2abc 把原生 `let` 的 TDZ 读取编译为同一个 hole-check，Node 差分只比较异常构造器和轨迹（guarded-captures.md §9）。新增 `guarded_reads_test`、`phased_guarded_reads_test`、`phased_guarded_captures_cli_test`（真实 es2abc fixture）。12 个候选全部越过原拒绝点，其中 OneWayTlsWorker、TlsServerWorker、FunctionUtil 完成；其余 9 个暴露后续原因（7 个 `PhasedMethodError::kControl`，1 个 `FamilyWriteError::kStore`，1 个 `ControlError::kCrossEntry`）。o16 InputDeviceRoutingSwitching 也完成：guarded 读取走新证明，未保护读取走原有初始化证明，没有开放 Round B。cc 核实了 FindAndListenAudioInputDevice 的早期读取都带有 hole-check，所以原 flags 下完成是可靠的；`language_source_corpus.mjs` 已改为新的分界，只有 OutputDeviceChangePause 仍依赖 TDZ 前提。cc 审查结论：原 flags 下 471 → **478/620**；`--language-source` 下 506 → **510/620**；两者都没有回退，也没有文本漂移；固定集 65/65；配对样本逐字节相同；定向集中的其余失败都在既有失败清单内（已在 c329fd2d 上复现） |
| 私有终止区域与类型化控制失败证据（2026-10-14） | Codex 第三十九轮，cc 审查（三轮迭代）。`PhasedMethodError::kControl` 不再折叠原因：新增 `ControlFailure`/`ExceptionControlFailure`/`PhasedControlFailure`，链路为 `kControl → ExceptionControlError → ControlError → ControlOwnershipError`，携带重复节点、进入弧、两侧区域边界、方法与原始/工作 PC（合成节点保留类型与 ID）；`abc_semantic --record-source` 不再丢弃类型化原因。Class A（7 个 `start` 方法：内部带分支的提前返回区域未被识别，共享尾部被重复认领）：建立独立的入口支配树、`AllAbrupt`/`ReachMeet` 摘要，单入口、全部路径 abrupt 且 ReachMeet 为自身的区域头才算私有终止。cc 两次拒绝文本漂移：第一次统一应用改变了 follow 的选择（37 个 record 漂移，o32/49868 的捕获声明被拆开）；第二次的双终止 if/else 被展开（6 个）。最终规则：沿用原 follow；只有原 follow 为虚拟出口，且另一臂的 ReachMeet 越出分支支配（存在可证明的共享 continuation）时才补 follow；两臂各自终止的 if/else 保留虚拟出口。验证器另外检查正常完成端口不在仍会执行的 lexical continuation 之前。新增 `control_terminal_test`、`terminal_regions.mjs`（真实 es2abc fixture，两组 flags 各 360 个 Node 场景）。7 个 `start` 越过原拒绝点，但都停在各自 `stop` 方法（节点 180/弧 182，区域 210→147）；它与 renderer.stop 一样属于 Class B（decision continuation 越过外围 stop），留待下一轮。cc 审查结论：原 flags 478/620、`--language-source` 510/620，都没有变化，0 回退，0 文本漂移；固定集 65/65；配对样本逐字节相同。`try_tree_test` 在 bc0b1dee 上同样 abort（rc 134），补入既有失败清单 |
| decision continuation 与外围 stop 相容（2026-10-14） | Codex 第四十轮，cc 审查。Class B：`Decisions()` 在共同祖先为虚拟出口时把私有 return 臂选为 decision join，共享臂因此越过外围 stop，尾部被重复认领。两组 flags 下同根因共 11 个 record（normal 3：o1 CardCalc/Index、o5 YearView；phased 8：o19/o26 的 7 个 `stop` 与 renderer.stop）。o38 SendCommandComponent 与 o18 handleMessage 是另外的 duplicate，单列。修复：decision 发现与最终 join 分开，在 `Regions()` 已知 enclosing stop T、提交归属前一次性确定。新增真实 normal postdominator 树，与 lexical follow 树、entry dominance 树分开（loop-discovery.md 记录三棵树的分工）。只有当 T 是有界区域的真实 stop、J₀ == R、Private(R)、T 后支配 S、R 不支配 T，且 prefix/作用域/边对应成立时，才以 T 替换 J₀；否则保留 J₀，或以新增 `DecisionContinuationError::{kPostdominator,kPrefix}` 拒绝。独立验证器从原始边复核。新增 `control_decision_test`、`decision_continuations.mjs`（真实 es2abc，两组 flags 各 2016 个 Node 场景，7 种变异全部检出）。11 个原拒绝全部消失：YearView 完成（cc 对照原源码核对 onAnimationStart 的语义一致；`||` 链以 phi 赋值形式输出，可读性另议）；其余 10 个暴露下一层（3 个 FunctionTreeError::kOwnership，2 个 kControl，3 个 CallReferenceError::kNotInline，1 个另一方法的 duplicate，1 个捕获初始化）。cc 审查结论：原 flags 478 → **479/620**，`--language-source` 510 → **511/620**；0 回退，0 文本漂移；固定集 65/65；配对样本逐字节相同；control 定向测试 9/9 |
| 拒绝义务与位置贯通（2026-10-14） | Codex 第四十二轮（只加诊断），cc 审查。`tree_failure.h` 定义固定大小的义务与位置证据：FunctionTreeFailure 保留原有枚举，新增 decision copies/prefix、catch scope/staging、expression ownership、deferred declaration 等义务，并保留底层 verifier 原因；原始/工作 PC 分开发布，缺失 PC 不再输出为 0，synthetic 节点保留类型与 ID。`deferred_failure.h` 记录真实 creator、child occurrence、cell、domain、allocation、initializing store，以及 ExternalRoot/PhasedParent/Placement/Binding 子原因。PhasedMethod kInput 保留 ExceptionFlowResult 的真实失败；LruCache 的空链补为 `RecordModuleKindError::kShared`；两处 SemanticProof PC 实为方法归属错误（o0 m5040、o20 m8556），已修正。两条发布路径与 `abc_semantic --record-source` 一致。重分类结果（round-42-refusals.md，`--language-source`）：kControl 拆为 DecisionPrefix 9 与 DecisionEdgeCopies 2；kOwnership 3 都是 ExpressionOwnership；kDeferredCell 10 都是 ExternalRoot；kInput 拆为 iterator 4、属性枚举 3、delete 1。新增 `tree_failure_test`、`tree_failure_cli_test`。cc 审查结论：479/620、511/620 都不变，0 状态变化，0 文本变化；固定集 65/65；配对样本逐字节相同 |
| 外部类根延迟需求回传 creator（2026-10-14） | Codex 第四十三轮，cc 审查。10 个 `FamilyTreeError::kDeferredCell > kExternalRoot` 属于同一机制：类成员通过捕获槽读取本次类定义的名字（Guarded，d0/s0）。creator 先建树、后准备类成员，需求无法回传。两阶段家族准备（`prepared_family`）：先完成默认参数投影、需求汇总和 root capture 重绑，按原 constructor/member 顺序收集外部需求，与普通子函数需求在 creator 建树前合并、一次 `MarkDeferredCells`，然后再建成员树。存储身份与请求身份分开。`family_tree.cc` 的 ExternalRoot 拒绝改为履约验证（identity/revision、cell、实际 `let` 声明、scope、store→初始化表达式），没有 allow-flag；root 的 TDZ 状态经 `root_capture.targets` 从已验证声明映射。不改激活边界，静态初始化时机、内外类绑定合并、异常父函数延期也不变。3 个跨块 CAPTURE（o3/o10/o29）不在范围内，manifest 逐字段不变。新增 `class_deferred_test`、`class_deferred.mjs`（真实 es2abc，Node 差分覆盖 self 引用、多创建点、初始化前/中读取、抛出后逃逸闭包、heritage 抛出、重入）。完成 6 个（o8/o15/o28 的 StyleConfiguration 与 Log）；其余 4 个暴露下一层（TimeUtils 是 phased 不支持的指令；三个 KeyboardController 是 kOwnership）。cc 对照原源码核对 Log 的语义：静态方法经 `$local2` 读取类绑定，TDZ 保持一致。可读性待改进：一个类以 `$value0`/`$local2`/`Log` 三个名字出现，合并需证明外层绑定不被重写。cc 审查结论：原 flags 479 → **485/620**，`--language-source` 511 → **517/620**；0 回退，0 文本漂移；固定集 65/65；配对样本逐字节相同 |
| checked capture read 组合进成员调用实参（2026-10-14） | Codex 第四十四轮，cc 审查。Round 38 把已验证的 read+HoleGuard 投影保留为独立 root，导致成员调用实参中出现 checked read 时引用无法内联（`CallReferenceError::kNotInline > kRoot > kCrossRegionValue`）。新增 `checked_read_event.h`，以 guard 作为原子读取事件的异常身份；`phase_corridor`/`phase_evaluation`/`phase_composition` 统一消费该视图，事件有序且 MayThrow。`ComposeCheckedCalls` 只从未满足的成员引用义务启动，已满足的调用与独立 checked read 保持原计划（零漂移规则）；证明期间不分配符号、名字或 owner。evaluation verifier 只接受两种互斥状态（独立 root，或有完整组合证据且外部消费唯一的 inline）；guard 始终是 `kGuardedCellRead`；`VerifyPhaseCompositions` 先复核成员、消费、catch 条件，再生成掩码。不支持的 catch staging 报 `kCatchState`。可消费已验证 inline 的模块读取 pair，但没有新增准入。新增 `guarded_call_test`、`guarded_calls_cli_test`（真实 es2abc，14 个 Node 场景，每组 5 种变异）。结果：3 个目标的 CALL 拒绝消失，但都停在各自 `stop` 的 `kExpressionOwnership`（88/85，op 33 对 owner op 31）；旧 flags 下 o16 FindAndListenAudioOutputDevice 完成，输出与 `--language-source` 逐字节相同；o32/49116 暴露 DecisionPrefix（m49302 347/342）。cc 审查结论：原 flags 485 → **486/620**，`--language-source` **517/620** 不变；0 回退，0 文本漂移；固定集 65/65；配对样本逐字节相同 |
| 既有失败清单（2026-10-13 核实） | 以下 30 个测试在会话起点 22e7423a 上同样失败，不在定向集中（全套测试暂停），不属于本会话的回退：file_generator_return(_loop)_source_test；literal_construct、mixed_literal、phased_literal、literal_closure_source、unguarded_literal_closure_source、derived_literal_receiver_source、unguarded_derived_literal_receiver_source；boolean_context_source_test、captured_receiver_source_test、class_tree_source_test、decision_snapshots_source_test、derived_cells_source_test、family_source_cli_test、forwarded_receiver_source_test、phased_arm_selection_source_test、reversed_captured_receiver_source_test、reversed_forwarded_receiver_source_test、reversed_initialization_captured_receiver_source_test、reversed_initialization_forwarded_receiver_source_test、snapshot_syntax_source_test、try_tree_source_test、try_tree_test（2026-10-14 补登，bc0b1dee 上复现）、tree_structure_test（2026-10-14 补登，22e7423a 与 c329fd2d 上同样 rc 134）、snapshot_syntax_test（2026-10-14 补登，a0302edb 上同样 rc 134）、async_semantics_test（2026-10-14 补登，22e7423a 上同样 rc 134）、unguarded_captured_receiver_source_test、unguarded_derived_cells_source_test、unguarded_forwarded_receiver_source_test、unguarded_reversed_captured_receiver_source_test、unguarded_reversed_forwarded_receiver_source_test、unguarded_reversed_initialization_captured_receiver_source_test、unguarded_reversed_initialization_forwarded_receiver_source_test |
| `window_navigation_graph_source_test`、`community_ability_graph_source_test` | 单独运行均通过（231s、205s）；与其他测试并行运行时，其 60 秒 worker 子进程会超时，属于资源争用 |
| `index_cli_test` | macOS 上首次通过（Darwin 断言限额未建立；Linux 的 prlimit 断言保留） |
| 探索集：40 个应用，`--value-source --language-numeric --language-constructors`，按元数据统一分类口径，模块 record 完整恢复 | `f0028f54`：81/611，整文件失败 1。S2–S4 后：430/620。受保护捕获的三个增量之后：**448/620**，整文件失败 **0**，无逐 record 回退 |
| **冻结留出集**：60 个从未接触过的应用（每个版本 15 个），共登记三次评估，均未用于调优 | 第二次：386/505（76.4%）。第三次（`28a8d453`，受保护捕获之后）：**395/505（78.2%）**，整文件失败 0，无逐 record 回退；新增的 9 个完整 record 全部通过 `node --check`。头号叶子 `ScopeError::kInitialization` 从 48 个降到 35 个 |

## 已知限制

- 文件级可达性已到不动点，声明级残留按 Codex 审查清单清理完毕；但保留文件内部是否还有
  内联后不再被调用的旧辅助函数，没有逐函数审计。
- 原因链的叶子粒度取决于各阶段错误枚举的粒度。例如 `FamilyTreeError::kContext` 被 30 多处
  检查共用，要更细的帕累托分析，需要把这类笼统的枚举值拆开。
- 透明重抛规则只在方法内所有区域都透明时生效；部分透明的方法仍走 phased 路径。
- 冻结留出集已登记两次评估。今后若用其中任何输入指导修复，该输入须转入探索集，并另选新的留出。
- `FailureDomain` 依赖编译器的 `__PRETTY_FUNCTION__` 格式；改为显式、版本化的序列化域是后续 S2 工作。
- 分配失败观测目前是进程级全局标志，接入并发（C8）前需要按任务归属重新设计，并补上
  nothrow new 的用例。

## 剩余门槛（按共识顺序）

S0–S4 已实施，Codex 第十轮复审已 APPROVE。下列各项按审计共识的顺序推进；后续能力工作按 `abc_capability` 报告的帕累托
顺序排优先级，不按样本逐个处理。

1. **当前缺口（帕累托顺序）**：冻结留出集中，头号叶子是 `CaptureCellError::kInput`（48 个
   record）。之后依次是 `FunctionEmitError::kKind`、`DerivedProjectionError` 和 `TreePrintError`
   （打印器的上下文与预算）。
   - `kInput` 已完成诊断，并与 Codex 达成设计共识，见 [受保护捕获](guarded-captures.md)。
     探索集中的 77 次拒绝全部是 `ScopeError::kInitialization`：类内自名绑定，或提升函数捕获之后
     才初始化的 `let`/`const`，子函数读取都带 TDZ guard。
   - 第 1 步已实施：原因链改为 `CaptureCellError::kInput → CaptureError::kScope → ScopeError`，
     帕累托现在能看到这一层，准入不变。
   - 第 2–3 步的第一个增量已实施：同块延迟 TDZ 声明。子函数的受保护读取记为 `kGuarded`；
     父函数在第一次 store 处输出 `let x = v`，并由 tree_flow、operands、lexical_stores 独立复核。
     新增 `guarded_captures_cli_test`，用 es2abc fixture 在 Node 下做差分，并用变异检测确认
     测试能发现提前声明。
   - Codex 第十一轮复审（`5836d200`、`98d806ec`）：**APPROVE**。
   - 第十二轮发现一项阻断问题 R1：中间函数自身带 guard 的读取会掩盖后代的 Language 义务。
     `31db00d2` 已修复，第十三轮复审为 **APPROVE**。
   - 后续增量：受保护义务的转发、唯一写入在后续块（声明语句必须直接位于分配所在的块语句中）。
   - 探索集完整 record 430 → **448/620**，无回退。`kInitialization` 从 64 个 record 降到 27 个。
     剩余类别为：类根路径、作用域收窄、未受保护的读取，详见
     [受保护捕获](guarded-captures.md) §7。
   - 第二位缺口 `FunctionTreeError::kExpression`（23 个）的原因链已贯通到
     `CallPlanError::kReference`：成员调用的 callee 读取早于参数中的选择区域。
     normal 路径的融合域已沿内联消费链延伸，探索集 448 → **455**，详见
     [成员调用引用](call-references.md)。
   - 第三位缺口 `FunctionEmitError::kKind`：15 次来自 async 前缀只允许 `mov` 的检查。第一版按
     相邻 opcode 放宽，被 Codex 第十五轮驳回（被删除的 acc 定义缺少 def-use 证明，且属于局部模式），
     已撤回。现在改为按类型化语义准入前缀，并在 CFG 上用数据流证明被删除的 acc 定义不可观察。
     探索集 455 → **461**，详见 `docs/design/async-lexical-prelude.md`。Codex 第十六轮要求把
     直线判定改成数据流，第十七轮（`8527050d`）复审为 **APPROVE**。
   - 剩余 17 个 `CallPlanError::kReference` 都出现在带异常处理器的方法里，例如链式的
     `.then(f).catch(g)`：callee 读取与调用被可抛出操作分到不同的 phase 块。对应
     [成员调用引用](call-references.md) 第 2 步尚未实施的 phased 共同引用证据。
2. **S5 余项**：1 GB 整进程预算与准入；macOS 上的观测与背压。`abc_semantic` 的资源字段改为
   在 JSON 序列化边界直接写入。
3. **C5 → C3 → C2 → C4 → C8**：语义上移到打印之前 → 一般结构化 → 选择表达式通用化 →
   协议迁移 → 有界方法调度器。
4. **9/1102 历史版本**：要给出对照锁定运行时的 lowering 证据后，才能在能力表中开放。

阶段一（固定五份）的未完项见 [Claude 交接](2026-10-12-claude-handoff.md) §4–6。按审计共识，
固定五份只作为回归集，不再是完成条件。

### Readable grouping slice 1 — unfinished WIP (2026-10-19)

- Added standalone occurrence-indexed `GroupingPlan` / re-deriving verifier,
  conservative syntax classification and prepaid iterative summaries. Added
  mutation and 200/201/400/800 exact-budget tests, plus a pinned Acorn grouping-token
  checker that preserves literal spelling, comments and line terminators.
- **Not wired into TreePrinter.** Existing parentheses, `(0, …)` wrappers, blocks,
  output policy/cache keys and source behavior remain unchanged. Projected use
  enumeration (declaration/boolean/nullish/loop/name envelopes), full grammar
  coverage and the es2abc/ark_disasm acceptance driver are still required.
- Full build and fixed source regression 65/65 passed for the foundation. This is
  component evidence only, not completion of the user's readability request;
  no cleaned output or compiler-equivalence acceptance is claimed.
- Fresh cohort checks of this non-integrated foundation: previous flags
  **526/620**, language-source **576/620**, zero complete-status or complete-text
  changes against the retained d4076bd2 cohort outputs. Grouping removals: **0**.
- Requested CLI/corpus/failure/receipt/manifest/ISA/call-spread/staged/position sweep
  plus the new grouping tests: **100/101**; `family_source_cli_test` remains the
  previously recorded failure. `grouping_plan_test` and `grouping_tokens_test`
  pass. Compiler equality, paired-sample acceptance and full Node differentials
  have not been run; these remain required before enabling output changes.

### Readable grouping slice 1a — print-time subset (2026-10-19)

- Supersedes the integration boundary above: no projected-occurrence adapter.
  `TreePrinter` classifies actual operand contexts after its print projections.
  Sequence/update/conditional/assignment emitters share `ReadableGrouping`;
  arguments, array elements/spreads and value arms use AssignmentExpression.
  Unknown contexts stay grouped. Prefix-update sign adjacency and update member
  bases remain parenthesized. Every `(0, …)` wrapper and every block is retained.
- Added production-printer/counting-sink/span tests and a five-form ordinary-call
  Node differential; standalone plan mutations and 200/201/400/800 exact budgets
  remain passing. Updated the progress-bar mutation's literal spelling only:
  `(this.options = ({controller: this.controller}))` becomes
  `(this.options = {controller: this.controller})`; the alias mutation still must
  be detected. No behavioral assertion was removed.
- Baseline d4076bd2 vs current: identical complete sets **526/620** previous flags,
  **576/620** language-source, **80/80** paired complete outputs. Acorn grouping-only
  checks and Node syntax checks pass **526 + 563 + 80** JavaScript files, with
  **13 ArkTS files explicitly unverified**. Removed pairs: **4,670 / 5,158 / 1,177**.
- Both default optimization and O0 compiler/disassembler checks independently:
  **526/0/0**, **567/0/9**, **80/0/0** pass/differ/unverified. No normalization of
  registers, branches, exceptions or metadata. Nine ArkTS files fail on both sides
  at pre-existing quoted export aliases. They are not passes. Tool hashes,
  commands, ten actual examples, text counts and remaining conservative contexts
  are in [readable-grouping.md](readable-grouping.md).
- Final grammar guards were followed by regenerated outputs: all **527 / 577 / 80**
  source files are byte-identical to the compiler-checked current copies.
  Evidence is under `build/review/paren/`, including `final-recheck.json`.
- Final full build passes; `ctest --preset source-regression -j 1` **65/65**;
  grouping tests **4/4** (including the printer Node differential). All generated
  JavaScript passes `node --check`: **527 / 564 / 80**. These include the extra
  partial JavaScript file in each cohort; the 13 ArkTS files are not Node checks.
- Final requested CLI/corpus/failure/receipt/manifest/ISA/call-spread/staged/
  position/grouping sweep: **102/103**. Sole failure is the documented pre-existing
  `family_source_cli_test` (`node escaped its owner or origin arena`). Also updated
  `assignment_arguments.mjs`'s spelling assertion from `f((target...))` to
  `f(target...)`; its value/order/receiver differential and both mutations pass.
  `git diff --check` passes. No commit or push performed.

### Readable grouping slice 1b (2026-10-19)

- Extended print-time contexts to statement expressions, function/arrow/class
  values, object member bases, declaration and return/throw values, condition
  operands and iteration/spread RHSs. A fixed-size statement-start flag follows
  the final leftmost print path; head syntax and lexical lookahead keep necessary
  groups. Function open/close actions share their decision. Name-inference
  envelopes, `(0, …)`, directives, optional boundaries and blocks are unchanged.
- Added 32 function-family context/name cases with a Node differential; object
  statement/value and reserved-name tests; retained independent grouping verifier
  mutations and 200/201/400/800 exact budgets. Text-dependent mutation sites were
  updated for removed parentheses; their original semantic assertions remain.
- OLD is a retained build of the clean **b24c0a92** main checkout, made before
  edits: the sandbox denied the requested worktree Git index write. Baseline
  identity/hash/build evidence and all runs are in `build/review/paren1b/`.
- Complete sets remain **526/620**, **576/620**, and **80** paired records. Both
  compiler modes independently: **526/0/0**, **567/0/9**, **80/0/0**
  pass/differ/unverified. Same nine pre-existing ArkTS export-alias failures,
  no bytecode differences. Token checks pass all **526 / 563 / 80** JavaScript
  pairs (13 ArkTS unverified). Removed pairs: **11,399 / 12,928 / 1,301**.
- Every new JavaScript output passes Node syntax: **527 / 564 / 80**. Final
  regenerated source and manifest record entries are byte-identical to the
  compiler-checked copies. Full context boundaries, ten examples and counts are
  recorded in [readable-grouping.md](readable-grouping.md).
- Final verification: full build passed; `source-regression -j 1` **65/65**;
  grouping/family/name targets **9/9**; updated integration targets **16/16**;
  requested CLI/corpus/failure/receipt/manifest/position/grouping/call-spread/staged
  sweep **96/97**, only the documented pre-existing `family_source_cli_test`
  owner/origin-arena assertion. Formatting-dependent mutation patterns and the
  partial-family return assertion were updated; semantic checks remain strict.
  `git diff --check` passed. No commit or push.

### Readable grouping slice 2 — identifier value-call wrappers (2026-10-19)

- Remove `(0, name)` only at value calls with a verified strict tree, supported
  declarative/module/global scope, a final identifier spelling other than eval,
  and no literal/replacement projection. Preserve member receivers, optional
  calls, constructor/tag contexts, typeof and inferred-name suppression.
- OLD is cc's 1d62926c executable. Complete sets remain **526 / 576 / 80**.
  Default compilation: **526/0/0**, **567/0/9**, **80/0/0**
  pass/differ/unverified. O0 pass/allowed/differ/unverified:
  **284/242/0/0**, **296/270/0/10**, **69/11/0/0**.
- Opt-in acceptance allows only zero loads immediately discarded by identical
  register/binding loads; all other assembly is exact. Strict remains default.
  Allowed deleted instructions **704 / 979 / 21**. Token and Node checks pass
  all **526 / 563 / 80** JavaScript files; 13 ArkTS token checks remain unverified.
  Nine pre-existing compile failures remain; O0 o15/45013 is additionally
  unverified without a token witness. No unapproved bytecode difference.
- Full evidence, wrapper counts and ten examples are in
  [readable-grouping.md](readable-grouping.md) and `build/review/paren2/`.
- Final verification: full build passed; fixed suite **65/65**; grouping **8/8**;
  required sweep **98/99**, only pre-existing `family_source_cli_test`.
  Broader receiver/reference checks **15/29**: the 14 registered receiver-family
  failures occur before printing; function-name and call-reference checks pass.
  Callee-reassignment and indirect-eval-alias Node differentials pass.
  Syntax including partial files **527/564/80**, zero failures. Final executable
  output matches compiler-checked text; `git diff --check` passes. No commit/push.

## seedrandom 的数组元素与后置自增（2026-11-21）

- 原始顺序第 59 条 seedrandom（3536575）在方法 3536832 的 PC 86
  转换旧数值，PC 90 递增该结果，PC 96 用同一个旧值写入私有数组。原来的
  字面量表达式无法独占这次转换。普通控制流现先保留原有写回与数值顺序，
  再在最后一次自有索引定义处由已保存的操作数构造数组。私有生存期、执行
  顺序、操作数可用性和原始位置继续由独立验证检查。
- 第 45–63 条 Release 定向批次由 11 条完整增至 12 条，另有 7 条跳过。
  其余 18 条清单项保持一致，原有源码、入口位置和方法位置逐字节一致，
  12 份 mjs 均通过语法检查。证据见
  `build/review/ordered-worktrees/after-config/build/review/native-fallback-comparison.json`。
- O0 和 O2 配对样例通过 276 组 Node 行为对照，覆盖共享转换、异常身份、
  接收者、负零、BigInt 和继承的索引 setter。同一测试的原 234 组场景
  通过，相关 CTest 7 项通过。`literal_plan_test` 在主线对照和这个
  工作树均于第 1139 行失败。日志位于上述验证目录的
  `native-fallback-node.log`、`native-fallback-tests.log` 和
  `literal_plan_primary_baseline.log`。

## renderersManager 的 for-in 获取前读取（2026-11-21）

- 原始顺序第 134 条 renderersManager（3567855）现完整输出。方法
  3568090 报于 PC 34，实际缺失的是 PC 28 的 TDZ guard 在透明重抛
  路径中的源动作。原词法加载和守卫已由同一个 GetValue 负责。恢复验证
  现在引用该已验证动作，保留原始边、异常目标及求值点。
- 第 131–137 条 Release 定向批次由 5 条完整增至 6 条。其余六条清单
  项一致，原有源码及方法和入口位置逐字节一致，六份 mjs 通过语法检查。
  证据目录为 `build/review/ordered-worktrees/after-config/build/review/record-134/`，
  比较文件为 `neighbors-final-comparison.json`。
- O0/O2 配对样例通过 50 组 Node 对照并识别仅枚举自有键的负面变体。
  独立验证在 O0、O2 和真实记录上拒绝缺少组合动作、异常目标变化、加入
  finalizer、缺少原始成员四类变体。相关 CTest 11 项通过。依赖样本
  目录的 CLI 测试使用主工作区的实际样本路径后通过。

## CSCardSDK 跨轮闭包绑定的前置证明（2026-11-21）

- `big.abc` 第 212 条 CSCardSDK（3605539）仍拒绝。方法 3606359 的 PC 3171
  是旧环境分析的 handler 汇合点。新的环境证明实际拒绝在 PC 3074 创建
  方法 3606497 的闭包。PC 3084 把闭包传给 `setOnFinish`，子方法 PC 80
  读取索引 1 的 slot，PC 84 执行 Hole 检查。父方法 PC 3106 才写入该
  slot。续轮从 PC 3137 读取上一轮的值，并在 PC 3154 写入新环境。
- O0 与 O2 的最小编译样例均验证了同一类拒绝。按官方反汇编解释两份
  ABC，各比较 1,280 条轨迹。首轮同步调用因 Hole 抛出 `ReferenceError`，
  次轮可在当轮写入前读到上轮的值，延迟回调则读各自轮次的绑定。每个版本
  有 500 条轨迹与直接执行配对 JS 不同，差异均与跨轮值可见有关。证据见
  `build/review/ordered-worktrees/ability-stage/build/card-sdk-renewal/check-lifecycle.mjs`。
  比较没有使用 Ark 设备。
- 真实记录定向 Release 回执保留 `kAmbiguousJoin` / `kSourceScope`，
  `environment_renewal_test` 与 `isa_environment_renewal_source_test` 均通过，
  后者包含 O0/O2 新反例和已有 body reset、finally、fresh-entry 正例。生成
  保留初始 Hole 检查及轮次值的可验证源码仍然待实现。

### 环境重建与闭包延迟声明合并

- `MarkDeferredCells` 保留已验证的环境重建声明，并添加闭包请求的声明。
  同一绑定和存储指令可合用，冲突或预算失败保留原计划。此前闭包请求会清空
  已验证的声明，导致后续 CellEvaluation 初始化验证失败。
- O0 和 O2 的 `mixed.js` 从 `CellEvaluationError::kInitialization` 恢复至
  完整，新增 60 次 Node 轨迹比较，涵盖首次提前调用、后续读取、回调身份数据
  和 await 之后的执行。三项定向 CTest 通过，其中包括冲突保持原计划的单测。
- 第 209–215 条真实 Release 定向比较的七条清单回执完全一致。六份已完整
  源码及入口、方法位置逐字节一致并通过 Node 语法检查。第 212 条仍等待
  可观察跨轮值的表示。证据见
  `build/review/ordered-worktrees/ability-stage/build/card-sdk-renewal/merge-neighbors-final/`。

### 按槽位验证循环环境恢复

- 原始环境证明分别保留可安全重置的槽位与不能消去复制的槽位。前者
  绑定原 Store Commit，后者记录阻止重置的原始 phase。独立验证重新计算
  分区。源码环境投影与已投影证书验证都保留 `kSourceScope` 拒绝。
- 第 212 条方法 3606359 的真实证明确认槽位 0、2 可以重置。槽位 1
  在 PC 3074 需要保留旧值，其传输由 PC 3137 读取并由 PC 3154 写回。
  第 209–215 条的回执保持一致，六份已有完整源码与位置图逐字节一致。
- 四项定向 Release CTest 通过。两份 O0/O2 反例验证槽位分区、
  删除或篡改 carry 证据被拒、原始证书仍不能投影。几何规模覆盖
  100、200、201、400、800 个槽位。后续需要核对恢复路径、循环语法
  所有权、闭包动态身份与 Hole 守卫，见
  [环境重建设计](environment-renewal.md#deferred)。

### 循环环境恢复的路径出口

- 环境重建证书从物理替换成功的 Commit 起步，保留复制区的原始正常、
  异常及传播出口。每条出口记录所有可达路径共同完成的不同槽位数。
  只计成功的写入 Commit，独立验证重新生成出口和计数。新增证明共用
  支配区间进行一次遍历，保留原有源码拒绝及资源策略。
- 第 212 条方法 3606359 的唯一恢复出口是 PC 3158 的 Commit 经
  ordinal 0 到 PC 3160，三个槽位均已恢复。真实第 209–215 条回执一致，
  六份既有源码及位置图逐字节一致并通过 Node 语法检查。
- 四项 Release 定向 CTest 通过。O0/O2 验证正常提前退出、跳过中间恢复
  后再汇合、写入 Commit 前进入 handler 和直接向调用方传播，并用删去
  单个 Commit 的可达性 oracle 复核计数。100/200/201/400/800 个槽位的
  计费工作量为 318845/644694/655105/1439914/3158976。真实证明见
  `build/review/ordered-worktrees/ability-stage/build/card-sdk-renewal/restore-frontiers-real-final.log`。

### 跨轮槽位与源码循环的词法位置

- 新增 `ProveCarryLoopPlacement`，从首次成功分配和完整恢复边扫描到源码
  循环头。前向检查正常、异常路径在该位置之前没有访问、写入或捕获目标
  绑定，反向检查所有入口均经过一次受认可的激活。它允许读取外层独立
  绑定和异常路径退出当前环境。独立的 `VerifyCarryLoopPlacement` 从实际
  `LoopStmt` 的 `LoopOrigin` 重新绑定工作 phase 与原始头，再重算证书。
- 对方法 3606359，真实分析证明首次 PC 2973 恢复到头 PC 2977，续轮从
  PC 3158 完整恢复，头的原始入边为 PC 2975 和 PC 3168 的 ordinal 0。
  隔离诊断构建的独立源码树控制校验也把此循环映射到原始 PC 2977。
  诊断构建仅用于取得控制树。第 212 条的生产回执仍是 `kSourceScope`。
- 四项定向 Release CTest 通过。O0/O2 变异覆盖首轮或续轮提前访问、提前
  写入或捕获、异常处理器访问、缺失激活的回边、外层独立读取、拆分和
  循环来源篡改。第 209–215 条回执一致，六份完整源码及双位置图逐字节
  一致。该证明不移动原始快照，源码发布还需要快照时机、守卫和捕获
  写入的完整独立验证。

## 第 1,643 条的多出口前向布局（2026-11-22）

1. **根因是否共用。** `getFileName` 的 PC 496 保护区在关闭协议中存在两个
   正常续接。现有异常控制投影要求一个正常续接。独立编译的普通 `try/catch`
   同样触发 `kMultipleExits`，O0 的三个目标是 PC 95、111、127，O2 的对应
   目标是 PC 59、64、69。这个例子中的三个目标共享尾部，发生在关闭协议之外。
2. **哪里还会触发。** 受保护体、处理器和有清理的嵌套语句均可能跳到不同续接。
   一个续接也可能紧邻外层语句。布局测试覆盖反向编号、三个目标、邻接目标缺失
   标签、跨错组件和环。640 组 Node 行为对照覆盖标签跳转、共享尾部、异常身份、
   处理器重抛、清理覆盖及保护区之后的调用抛出。
3. **哪些前提下可直接复用。** 从含真实出口的语句到目标在同一前向组件内，且
   目标严格在后，即可用一套标签区间。1、3、200、201、400、800 个出口验证
   编号无关和几何规模的工作量。覆盖布局与行为模型，SDK O0/O2 输出仍提供复现。
4. **是否由同一机制覆盖。** `BuildForwardForestLayout` 使用现有的拓扑排序和
   标签区间闭合。嵌套出口在调用方的图中只有排序和标签义务。布局独立校验检查
   区间及组件。异常控制投影仍需为每条真实 `TryExitUnit` 绑定目标、处理跨循环
   或父保护区，并在原始边赋值之后生成跳转。`getFileName` 的显式迭代获取、原始
   接收者调用和关闭状态仍需恢复。

- 定向 Release CTest 6 项通过。前 1,679 条的清单逐字节一致，1,665 份完整
  源码、一份部分源码及两类位置表逐字节一致。仍是 1,665 条完整、9 条仅结构、
  4 条拒绝和 1 条部分恢复，唯一部分恢复记录 `AlogUtil` 仍省略 `getFileName`。
  对比证据见 `nested-forward-layout-1679-summary.json`，编译复现见
  `build/review/nested-forward-layout-sdk/`，测试见
  `build/review/nested-forward-layout-final-checks.log`。

### 真实 `try` 出口接入前向布局

1. **根因是否共用。** 第一处限制是异常投影用单一正常续接代表整条 `try`。
   普通 `try/catch` 的 SDK O0 和 O2 均在旧二进制触发该拒绝，两个版本现在
   都完整导出。真实 `getFileName` 的原始控制也通过独立校验。保护区 0 的
   PC 538 和 PC 543 两条原始边抵达 PC 546，PC 609 抵达 PC 614。保护区 2
   的另外三条原始边分别抵达 PC 719 或 PC 723。
2. **哪里还会触发。** 7 组编译样例覆盖三个出口共用尾部、循环中的 `try`、
   `try` 中的循环、穿过父 `try`、相邻分支直接进入尾部、跨出口携带值和
   `finally`。14 份导出文件通过 5,670 组以 SDK 反汇编为基准的 Node 对照，
   比较原始抛出值身份、处理器归属、复制所携带的值、求值次数和顺序。150 组
   `finally` 轨迹与直接运行配对 JS 不同。SDK 将一部分清理调用放在内层
   `try` 的保护范围内，对照保留实际字节码的异常分发。
3. **哪些前提下可直接复用。** 当前向目标与外层锚点同属可验证的组件时，
   实际出口使用同一标签布局。跨父保护区先抵达直接父出口，再按父作用域
   路由。源码先执行原边里的赋值，再执行跳转。测试覆盖缺失或篡改标签、
   跨错组件、环、资源不足与分段后的长走廊。样例具备端到端源码证据，
   真实 `getFileName` 达到控制校验证据。
4. **是否由同一机制覆盖。** 异常投影从原始 `TryExitUnit` 派生源出口、
   外层锚点与目标。循环投影复用普通入口校验，前向布局复用原有标签块与
   `RegionTransfer`。校验从原图重建关系，篡改真实出口指向的标签会被拒绝。
   原生迭代证明保留单续接查询。显式路线的定向探查越过控制阶段，在求值
   输入处得到 `HoleProtocolError::kEscape`。见证值 234 是 PC 638 的
   catch 载荷。该处理器在当前输入抽象中接收 PC 596 可能携带 Hole 的显式
   抛出。原有 `kGuardedNonHole` 复测保持同一拒绝。单独给输入绑定原始 flow
   和 SSA，并选用现有 `kGuardedCatchPayload` 后，原始控制与 Hole 传递均通过
   校验。生产路线仍需把该证明接入显式恢复。原始迭代获取和调用接收者仍需
   源语义证明。

- 前 1,679 条生产清单、完整和部分源码及两类位置表逐字节一致。当前为
  1,665 条完整、9 条仅结构、4 条拒绝、1 条部分恢复。`AlogUtil` 仍只省略
  `getFileName`。证据见 `try-nested-transfers-1679-summary.json`、
  `build/review/try-nested-transfers-alogutil.log` 和
  `build/review/try-nested-transfers-sdk/` 下的 `explicit-alogutil/manifest.json`、
  `probe-hole.log` 及 `probe-activation-hole.log`。
- Release 定向 CTest 36 项通过 34 项。两项用户 `try` 成员测试在基线和此次
  均于 `for_of_iteration_test.cc:203` 失败。生产 `getFileName` 仍仅运行
  一次 `close_solve`。日志见 `build/review/try-nested-transfers-final-ctest.log`
  和 `build/review/try-nested-transfers-sdk/production-alogutil.log`。

### 已使用 catch 载荷的证明交接

1. **根因是否共用。** 传输输入校验允许在 SSA 中携带 Hole。原先即使后续
   求值会拒绝已使用的 catch 绑定，准备阶段也只在传输输入失败时才请求支持
   循环激活和 phi 的载荷证明。第 1,643 条 PC 638 的 catch 明确复现这一
   断点。普通循环中的受守卫合流和回边也复现同一问题。
2. **哪里还会触发。** 只要某种 lowering 让 catch 载荷通过读取或 phi 输入
   参与后续求值，守卫与抛出在同一循环就可能超出较轻证明的范围。新用例
   覆盖循环续入、两个 phi 来源、回调抛值和绕开守卫的反例。反例保留 Hole
   并得到 `kEscape`，正例完整发射类方法并通过 288 组 Node 对照。SDK API
   18 的原有 O0 样例另通过 216 组，O2 的迭代器关闭拒绝与基线一致。
3. **哪些前提下可直接复用。** 原始 SSA 已验证，相关 catch 仍有被读取或携带的
   Hole 载荷，且原有较轻证明尚未排除它。证明检查每条实际进入 catch 的抛出
   边，条件、值及其激活保持匹配。原抛出值的其他使用保持自己的值域。资源
   消耗在同一个方法额度下计入，包括被替换的输入验证。
4. **是否由同一机制覆盖。** 准备阶段使用现有 `kGuardedCatchPayload`，保留
   同一份绑定原始 flow 和 SSA 的证书供 IR 和求值验证消费。已有完整证书时
   跳过再分析。真实生产 `getFileName` 的 `close_solve` 现在消费
   `guarded=true` 的输入，调用次数仍为一。定向构建切到显式控制路线后，越过
   PC 638 的载荷检查，在 PC 136 的 `ValueIteratorAcquire` 得到求值表示
   拒绝。显式迭代获取与保留接收者的调用仍需各自的运行语义证明。

- 前 1,679 条保持 1,665 条完整、9 条仅结构、4 条拒绝、1 条部分恢复，完整
  清单、已发布源码和两类位置表均逐字节一致。`AlogUtil` 仍只省略
  `getFileName`。证据见 `catch-payload-handoff-1679-summary.json` 和
  `build/review/catch-payload-handoff/` 下的 `production.log`、`red.log`
  及 `explicit-candidate/manifest.json`。
- Release 定向 CTest 41 项中 39 项通过。两项用户 `try` 成员测试仍在基线的
  `for_of_iteration_test.cc:203` 失败，见 `final-ctest.log`。

### 显式迭代获取与对象检查

1. **根因是否共用。** 原始 `GETITERATOR` 和 `throw.ifnotobject` 已经进入
   同一求值 IR，缺口在源码表示。`getFileName` 的 PC 136 在旧显式构建停于
   `ValueIteratorAcquire`。单独获取、获取后检查及异常处理均可以使用同一宿主
   绑定核验。依照锁定的 Ark runtime，获取可直接返回不可调用的属性值，
   对象检查是另一条独立的异常操作。
2. **哪里还会触发。** 同步迭代协议的编译、优化或组合方式可以留下独立获取
   或检查。用例覆盖属性 getter、原始 `this`、非 callable 结果、可调用函数
   结果、getter 与调用抛出、检查的 TypeError 和公共 `Symbol`/`Reflect.apply`
   被替换。独立作用域用例覆盖父作用域 TDZ 遮蔽、兄弟作用域、缺少绑定及
   两个原语配到同名绑定。
3. **哪些前提下可直接复用。** 调用方提供与原始 Ark realm 相符的不可变词法绑定。
   原操作只消费一次已验证的输入，成功值或异常仍走原边。两个方法用锁定 ISA
   fixture 完整发射，通过 86 组 Node 行为对照。Node 测试使用捕获原语的宿主
   实现，验证源码按约定调用及保持恢复语义。树校验拒绝把获取替换成检查。
4. **是否由同一机制覆盖。** 两条指令共用 `HostIteratorExpr`、求值排程、
   操作/操作数校验和已声明的宿主绑定验证。绑定缺失时，发射在写入前拒绝。
   真实方法的显式定向构建越过 PC 136，到 PC 151 拒绝了 `ValueInvoke`，原因是
   当前调用计划无法把保存并合流的 callee 还原为成员读取。后续需能独立证明及
   发射这次调用的已保存 callee、原始 receiver 和参数。

- 前 1,679 条默认产物与基线逐字节一致。仍为 1,665 条完整、9 条仅结构、
  4 条拒绝、1 条部分恢复。`AlogUtil` 仍只省略 `getFileName`。证据见
  `explicit-iterator-host-1679-summary.json` 和 `build/review/explicit-iterator-host/`
  下的 `source.jsonl` 与 `actual-explicit/manifest.json`。
- Release 定向 CTest 37 项中 35 项通过。两项原生 `for…of` 成员测试仍在基线的
  `for_of_iteration_test.cc:203` 失败。作用域测试同步 `090a4b70` 的全局读取
  规则，继续拒绝隐式 `arguments` 并允许读取 `eval`。见 `final-ctest.log`。

### 用同一调用计划恢复已保存的 callee 和原接收者

1. **根因是否共用。** 原调用计划将显式接收者调用的源码表示限定为成员引用。
   `AlogUtil.getFileName` 的 PC 151 执行同一调用，但 callee 可能来自缓存
   的 `.next` 或先前读到的 `.return`。旧计划的 `kNotPropertyResult`
   拒绝与跨其他求值保留的 getter 结果、实参接收者和属性 base 不同的情况
   共用这个表示缺口。
2. **哪里还会触发。** 验证了参数直接携带 callable、属性读取后的赋值和
   副作用、额外使用同一 callee、不同 receiver、固定零/两个参数以及 range
   形式和拷贝寄存器。行为对照还覆盖 getter、居间调用和目标调用抛出，
   callable proxy、非 callable、误读 `.call`/`.apply` 及替换公共
   `Reflect.apply`。
3. **哪些前提下可直接复用。** 原始指令须已归一为显式接收者和寄存器参数，
   目的作用域须提供原 realm 的不可变调用原语。三个锁定 ISA 样例完整发射，
   固定参数与 range 等价体得到相同源码，并通过 39 组 Node 行为对照。
   树校验拒绝调换 callee 和 receiver 或参数顺序。目的作用域校验拒绝绑定
   缺失、遮蔽及与迭代原语重名。数组 apply 仍使用独立的参数列表证明。
4. **是否由同一机制覆盖。** 普通和分阶段路径走同一调用计划，优先保留
   已证明的成员引用。显式形式消费求值计划中相同的原操作数，发射复用原有
   宿主词法核验，不新增按 opcode 或样本匹配的分支。真实 record 的探针
   提供了三个原语，越过 PC 151，随后拒绝于源码树的 forward-label
   transfer 来源。该阶段证据位于 `build/review/hosted-call/real-host/`，
   完整方法输出仍待后续控制来源与语义验证。

- 默认前 1,679 条重新导出的清单和 4,998 个源码及位置产物与原基线逐字节
  一致。1,665 条完整、9 条仅结构、4 条拒绝、1 条部分恢复。
- Release 定向 CTest 48 项中 46 项通过。两项用户 `try` 原生迭代测试仍在
  `for_of_iteration_test.cc:203` 失败。日志位于
  `build/review/hosted-call/regression-ctest.log`。

### 整段 try 完成后的标签转移

1. **根因是否共用。** `getFileName` 的前向标签有一处从整段 `try` 正常
   完成后退出。控制投影已经验证目标和路径，源码树的来源映射遗漏了
   `TryControlUnit`。这个缺口属于所有使用该终结点的前向布局。
2. **哪里还会触发。** `try/catch` 正常汇合后跨外层标签时可出现同类转移。
   测试同时复验了从普通块、真实边和显式 try 出口进入前向标签的变体，
   包括 SDK O0/O2 的多目标、共享尾部、嵌套循环和清理行为。
3. **哪些前提下可直接复用。** 经过控制验证的标签转移须确实来自整段
   `try` 的终结点。单位测试在三个字节码 profile 下验证对应的 `TryId`，
   并继续运行真实边、出口及篡改控制图的验证。
4. **是否由同一机制覆盖。** `RegionTransferOrigin` 由树构建和独立流
   校验共用。标签语句使用 `TryOrigin`，原始边上的值复制仍执行一次。

- 真实第 1,643 条定向构建提供三个宿主原语后，清单标记
  `source_complete=true`，`AlogUtil.mjs` 通过 Node 语法检查。8 组带
  文件接口替身的真实源码运行检查，覆盖空输入、缓存 next、非对象结果、
  原始异常身份和 close 首次抛出后复用已保存的 return。后者只读取一次
  `.return`，调用两次且接收者相同。真实系统模块及 Ark 设备执行仍待验证。
  此处的默认入口和方法位置表仍为空。证据位于
  `build/review/hosted-call/real-host-with-origin/` 和 `real-host-smoke.log`。
- 当前默认导出前 1,679 条的清单和 4,998 个源码及位置产物逐字节一致。
  默认解析仍在部分源码中省略 `getFileName`，因为 CLI 没有注入这些
  宿主能力。Release 定向 CTest 48 项中 46 项通过，上述两项基线失败
  同位置复现。证据位于 `build/review/hosted-call/origin-default-1679-summary.json`。

### 正式记录导出携带宿主能力及产物依赖

1. **根因是否共用。** 原语此前只能经个别函数或类的作用域注入。整条 record
   没有输入这些能力的入口，也没有携带实际源码依赖的产物字段。这个缺口同样
   影响模块体、普通嵌套函数和类成员。
2. **哪里还会触发。** 入口覆盖 ESM、脚本及 CommonJS。打印依赖随实际
   函数体和嵌套类向外传递。公开 API 的锁定 ISA 用例分别验证只用获取、
   只用显式调用、配置了原语但代码未用、绑定与记录名冲突，以及产物脱离
   调用方名字缓冲区后仍保留原名。
3. **哪些前提下可直接复用。** 调用方须在真实目的地提供约定的不可变
   词法能力。真实第 1,643 条经 `BuildRecordSource` 的正式接口生成完整
   源码，与上轮定向探针逐字节一致，清单只记录实际使用的三个原语。
   Node 语法检查和 8 组带替身接口的运行复验通过。设备端执行仍待验证。
4. **是否由同一机制覆盖。** 使用同一作用域检查及宿主迭代策略。打印器只在
   写出调用时登记依赖，计数和写入须得到相同的集合。导出产物拥有这些名称。

- 默认导出前 1,679 条清单和 4,998 个源码及位置文件逐字节一致。Release
  定向 CTest 55 项中 53 项通过。两项原生 `for…of` 基线失败同位置复现。
  证据见 `build/review/record-host/` 下的 `alog-util/manifest.json`、
  `alog-util-smoke.log`、`default-1679-summary.json` 和 `regression-ctest.log`。
- 补验第 1,680–1,719 条，在同一宿主配置下 40 条完整。第 1,651 条
  `FalconNativeSupportHelper` 仍是前缀最早的完全拒绝记录，宿主配置下
  诊断与默认一致。其静态初始化器 4786256 含真实异常区，类自引用证据及
  作用域通过，源码草稿在 `BuildClassSelfClassDraft` 的普通体限制处拒绝
  分阶段初始化器。证据见 `class-self-probe-1651.log` 和
  `record-1651-initializer-instructions.txt`。
- 同一宿主配置复验前 1,679 条，只改变第 1,643 条的清单及源码。其余
  4,995 个源码和位置文件逐字节一致。合计前 1,719 条中 1,706 条完整、
  9 条仅结构、4 条拒绝。见 `hosted-prefix-summary.json`。

### 第 1,651 条的分阶段静态初始化器复现

- SDK 独立编译的 `static-catch.js` 和 `static-catch-closure.js` 在 O0/O2
  均通过类自引用作用域证明，在同一普通体限制处拒绝。仅移除异常处理的
  `static-self-control.js` 在 O0/O2 均完整输出。现有分阶段外层和异步成员
  源码回归通过，进一步界定失败位于**静态初始化器本身**。
- 保留异常控制但移除类名引用的 `static-catch-control.js` 进入普通
  初始化器读取路径，在语义读取阶段拒绝。两条路径分别假设普通体。
  可复用的修复应先按真实初始化器所有者选择普通或分阶段输入，再共用
  初始化顺序、异常派发与公开提交校验。类自引用与闭包需要额外核验真实
  绑定身份。语义验证涵盖一次执行、处理器的异常身份及重抛后阻止类公开。
- `build/review/record-host/class-self-phased-fixtures.json` 记录四组源变体
  在 O0/O2 的导出结果。`static-catch-oracle.mjs` 在原始源码上验证正常、
  捕获和重抛三条路径，共 6 组，供后续源码往返对照。

### 第 1,651 条的分阶段静态初始化器恢复

1. **根因是否共用。** 普通类的读取器和类自引用的草稿构建各自要求普通体，
   因此两条路径都会在静态初始化器含异常区时拒绝。接入分阶段分析后另有两个
   独立缺口。族写入分析未识别静态初始化器的所属类作用域，封闭在其中的子函数
   捕获类名时被拒绝。接收者字段分类也曾因图包含阶段而拒绝，现场在 PC 4 将
   第一次字段定义送进对象字面量计划。
2. **哪里还会触发。** 独立 SDK 样例覆盖无类名读取、直接读取、闭包捕获，以及
   静态字段和捕获闭包与 `try/catch` 组合。检查字段声明前后的可见性、正常与
   捕获路径的顺序、原始异常身份、处理器重抛及 `try` 外字段初始化抛出。
3. **哪些前提下可直接复用。** 静态初始化器必须匹配实际类所有者及所属作用域，
   捕获需要真实绑定传递，字段定义需要已证明的接收者身份及类字段目的地。
   O0/O2 导出通过 26 组 Node 行为对照。真实第 1,651 条以默认参数完整导出，
   通过 Node 语法检查和 3 组带依赖替身的行为检查。当前证据覆盖源码导出及
   上述行为。真实系统依赖、设备执行和此次未测的迭代组合仍待验证。
4. **是否由同一机制覆盖。** 实际初始化器所属函数提供分阶段控制和异常图，
   静态字段与语句共用既有分阶段求值和树校验。类作用域证明提供类名身份，
   族写入分析继续核验子函数捕获。接收者字段分类共用类型化的 `DefineField`
   和接收者身份检查，树与发布阶段验证异常路径及字段位置。

- Release 构建后定向 CTest 66 项中 64 项通过。既有两项原生 `for…of`
  用户 `try` 测试在 `for_of_iteration_test.cc:203` 同位置失败。
- 默认重跑前 1,679 条，得到 1,666 条完整、9 条仅结构、3 条拒绝、1 条部分。
  只有第 1,651 条清单变更，原有 4,998 个源码及位置文件逐字节一致。
  另经正式宿主能力接口复验第 1,643 条，清单及源码一致，8 组 Node 行为检查通过。
  见 `build/review/phased-static/` 下的 `default-1679-summary.json`、
  `behavior-final.log`、`real-smoke.log`、`alog-util-host-smoke.log` 和
  `regression-ctest.log`。

### 第 1,666 条的默认参数与剩余参数组合

1. **根因是否共用。** `LogUtil` 方法 4793320 的 PC 11 执行 `copyrestargs 1`，
   frame 有两个参数，方法 `.length` 为 0。适配器误把剩余参数起点等同于
   `.length`。同一假设还影响默认签名和 ABI 的互斥布局，以及默认表达式、
   分阶段默认值和捕获参数的执行边界校验。后者只认识标量提交和默认判断。
2. **哪里还会触发。** 默认参数或剩余参数单独存在均可恢复。组合验证覆盖
   多个默认值、普通参数在前、成员调用和 getter 默认表达式、闭包捕获、
   类方法、构造器、箭头、异步函数、数组默认值及分阶段 `try/catch`。
   最初部分 O2 变体越过 ABI 后在变量规划中再次拒绝，定位到参数提交后的
   真实下一步是剩余数组创建，旧校验要求直接到标量提交。
3. **哪些前提下可直接复用。** `copyrestargs` 的原始 frame 和隐式参数读取须
   通过既有所有权、执行次数和效果顺序校验。默认值仍需独立证明其条件、
   作用域及异常路径。ABI 取首次默认值或剩余参数之前的参数数量作为源码
   `.length`。SDK O0/O2 按原始 JS 对照了 58 组行为，包含缺参、显式
   `undefined`、`null`、参数及数组身份、默认值抛出和函数体捕获。分阶段体
   中含 getter 默认值的探针仍在 `RestOwnershipError::kOrder` 拒绝，须证实
   调用阶段的可观察默认表达式可迁移。生成器组合仍在函数发布时拒绝。
4. **是否由同一机制覆盖。** 普通和分阶段签名复用同一个剩余参数所有权证明
   和 ABI 检查。默认表达式、捕获参数、分阶段默认值共用参数流索引，沿
   真实默认判断、剩余数组创建及参数提交核对顺序。默认表达式发布时建立并
   校验同一份端口结果，独立校验入口继续支持篡改测试。

- `LogUtil` 默认完整导出，生成的模块通过 Node 语法检查和 16 组带日志
  模块替身的运行检查。验证了四个日志方法的 `.length`、省略或明确传参、
  剩余参数顺序、热补丁分流、数组新鲜性和异常身份。真实系统模块与设备
  执行待验证。定向 Release CTest 37/37 通过。
- 默认复验前 1,679 条，1,667 条完整、9 条仅结构、2 条拒绝、1 条部分。
  仅第 1,666 条清单变化，已有 5,001 个源码和位置文件逐字节一致。证据见
  `build/review/default-rest/` 的 `default-1679-summary.json`、`real-smoke.log`、
  `integration-final.log`、`boundaries.log` 和 `regression-ctest.log`。

### 第 1,670 条的嵌套迭代返回复现

- `DeviceConfigUtils.parseLevelManuModelVer` 的关闭路径已定位到
  `ClosePriorityReason::kExpectedOriginal`。PC 1107 的关闭成功后仍返回调用方，
  但入口待返回值 SSA 422 和出口 SSA 44 只在值身份索引里共享来源 422。
  现有归一化只对方法入口值接受这种别名。现场仍需要证明关闭期间保留的是同一次求值。
- 独立编译双层 `for…of` 并从内层 `return make(j)`，O0 完整导出，O2 在
  同一个义务失败。关闭成功后的 SSA 39 与入口 SSA 151 同源。单层循环的
  循环外求值、循环内求值和外层 `try` 包裹用例在 O0/O2 完整导出。
  内层用户 `try/catch` 的另一用例较早拒绝于 `CloseEntryError`，保留独立诊断。
  证据位于 `build/review/default-rest/record-1670-return.log`、
  `device-fixtures/nested-trace.log` 和 `device-fixtures.log`。

### 嵌套迭代关闭传递原返回值和协议状态

1. **根因是否共用。** 真实记录的关闭入口前，SSA 44 已在 PC 986 合流，
   PC 997 的入口边可以读取它。独立嵌套样例同样在外层关闭入口前保留 SSA 39。
   旧分析只提供全局归一后的载荷编号，越过入口前合流的原始重放缺少该值。
   载荷恢复后暴露第二处缺口。原始关系保守包含跳过关闭的 guard 结果，
   优先级检查在完成端口证明过滤协议状态前就将其拒绝。
2. **哪里还会触发。** O0/O2 覆盖双层和三层关闭、返回值拷贝、外层
   `try/catch`、更早耗尽的迭代和未选中值。条件双来源及跨迭代复用局部变量
   另做了完整导出验证。已知内层用户 `try/catch` 的不同形态仍可在关闭
   入口派生阶段拒绝，需独立核验其步进与捕获路径。
3. **哪些前提下可直接复用。** 透明拷贝和原完成路径选中的 phi 输入可以
   跟踪到真实入口边上已有的载体。原始重放独立检查入口可用性和关闭后所读
   值。原始 GuardBypass 必须保持相同完成，符号状态仍拒绝在可达的非 Throw
   路径跳过应执行的关闭。可达出口不从相同静态定义番号推断执行次数或值身份。
4. **是否由同一机制覆盖。** 每个方法共用按原始节点索引的到达边，沿已有
   完成路径选择 phi 输入，然后将载体交给现有入口绑定和关闭重放。源码拓扑
   从既有完成端口证明复制当前 action 的可达出口，继续使用同一套优先级和
   已关闭协议状态。独立端口验证及篡改检查在新 O2 样例上通过。

- 新增 SDK O0/O2 测试共完成 508 组 Node 行为对照。验证了返回对象身份、
  调用与关闭顺序、关闭 getter 或调用抛出、无 `.return`、原始异常优先级、
  非对象结果和完全耗尽。Release 定向 CTest 37/45。八项失败均在前版实现
  的 `for_of_iteration_test.cc:203` 同位置复现。
- 默认前 1,679 条仍为 1,667 条完整、9 条仅结构、2 条拒绝、1 条部分。
  5,004 个既有源码及位置文件逐字节一致，只有第 1,670 条的诊断变化。
  其下一处拒绝位于 `parseLevelManuVer` 方法 4795317 的 PC 101，类型为
  `CallReferenceError::kNotInline`，在跨区域保留的属性值上调用。提供正式
  宿主调用原语后推进到同方法的独立树语义校验。记录尚待完整导出。
- 证据位于 `build/review/close-return/` 的 `default-1679-summary.json`、
  `integration-final.log`、`fixture-completion-ports.log`、`regression-ctest.log`、
  `baseline-ctest.log` 及 `record-hosted/manifest.json`。

## 重放已提交的分支求值方案（2026-11-22）

1. **根因是否共用。** `DeviceConfigUtils.parseLevelManuVer` 的 PC 101
   成员调用通过了接收者、TDZ 检查和求值顺序证明。组合后重放分支方案时，
   新候选在筛选前已参与依赖分组，使已有方案无法重证，最终撤回有效组合。
   单独移除产生新候选的 PC 172 组合能保留原方案，失败也随之移到 PC 172。
   闭包、静态方法、带外层分支的 O0/O2 独立字节码均可复现。
2. **哪里还会触发。** 新融合改变某个分支值的使用方式时，候选可能进入同一
   求值依赖组。已复现短路与可选链组合后接 `for…of`、接 `for…in`，以及用
   显式三元表达式替换可选链。无循环、普通属性读取和 `while` 对照在旧版已
   能导出。TDZ 检查、别名和消费者存储关系各自仍由现有证明核验。
3. **哪些前提下可直接复用。** 已发布的分支求值方案仍需重证作用域、
   选中分支、异常派发和消费位置。尚未发布的候选仅在发现或采纳新方案时
   参与分组。O0/O2 执行对照覆盖 170 组，比较 TDZ、成员接收者、getter
   与参数次序、短路、迭代耗尽和关闭异常。原有分支、守卫和成员调用测试复验。
4. **是否由同一机制覆盖。** 组合后的刷新和独立求值校验共用
   `OperandSelections` 的已提交方案重放。分组前按分支身份筛选，保留所有
   区域用于原有的分支、作用域和求值顺序证明。分支索引线性，独立校验仍
   比较每份证明并检查缺少证明的分支和值。强制走显式宿主接收者调用时，
   属性基值和接收者仍可能共享一个表达式节点。那条路径另需证明接收者快照
   的身份和寿命。此次完整记录使用原生成员调用。

- Release 定向 CTest 36/37。`guarded_reference_arms_test.cc:249` 的精确
  工作量断言在链接原始求值实现后同位置失败。
- 默认前 1,679 条为 1,668 条完整、9 条仅结构、1 条拒绝、1 条部分。
  只有第 1,670 条从拒绝转为完整。5,004 个既有源码及位置文件逐字节一致。
  `DeviceConfigUtils.mjs` 通过 Node 语法检查和使用替代模块的 8 组执行
  冒烟检查。第 1,673 条 `SwitchManager` 在方法 4797079、PC 612 仍有
  关闭路径完成证明缺口。第 1,643 条 `AlogUtil` 仍为部分输出。
- 证据位于 `build/review/device-call/` 的 `default-1679-summary.json`、
  `selection-probes-2.log`、`consumer-probes.log`、`regression-ctest.log`、
  `baseline-guarded-test.log`、`committed-test-final.log` 和 `record-smoke.log`。

## 嵌套迭代关闭的保护范围及外层步进（2026-11-22）

1. **根因是否共用。** `SwitchManager.modifyEngineJsonByConfig` 的内层
   关闭在 PC 655 读 `.return`。两段关闭出口拷贝和跳转分别位于 PC 194–212
   及 PC 1061，落在编译器包装的保护区间两侧。关闭边界原本只允许上界之外的
   传输节点，第 3、6 个保护区间因此误判。修正区间后，真实记录和 SDK O2 的
   同类双层 `for…of` 一起推进到源码树验证。后者假定所有 `continue` 都
   直接进入目标步进，遗漏已由构建器插入的内层关闭。
2. **哪里还会触发。** 区域前、后或两侧均可布置同一关闭的出口传输。原始
   字节码测试涵盖两侧拷贝及跳转、出口外可抛调用、未证明的用户 `try`、
   可观察的寄存器逃逸与非预期入口。SDK O2 样例涵盖内层匹配后退出并推进外层，
   以及退出前额外回调。O0 对照仍拒绝于独立的树流路径验证。带显式标签的
   外层 `continue` 样例可能更早拒绝于关闭入口推导，保留该缺口。
3. **哪些前提下可直接复用。** 原始路径须由纯、单正常后继节点组成并到达
   已证明的切出边。含可抛事件、非透明分支或循环的路径继续要求保护范围。
   源码 `continue` 须从实际内层开始，沿同一种完成类型逐层关闭，最后抵达
   指定外层的原生步进。SDK O2 两个样例通过 1,196 组 Node 行为对照，覆盖
   耗尽、正常关闭、getter 或调用抛出、非对象结果和原始异常优先级。
4. **是否由同一机制覆盖。** 关闭边界共用一次记忆化遍历求保护上下界，
   然后保留原始端口、包装归属、异常派发与私有值校验。源码的 `break`
   和跨迭代器 `continue` 共用原有关闭链及终点证明，单轮内 `continue`
   仍验证直达本轮步进。关闭边界用例涵盖 200/201 和 400/800 节点规模。

- `SwitchManager` 在默认 Release 完整导出，通过 Node 语法检查及使用替代
  模块的 8 组冒烟检查。定向 CTest 42/50，八项失败位于先前基线的
  `for_of_iteration_test.cc:203` 同一断言。
- 默认前 1,719 条为 1,709 条完整、9 条仅结构和 1 条部分输出。对比前版
  1,679 条及同序后 40 条的产物，只有第 1,673 条从拒绝变为完整，
  5,127 个既有源码及位置文件逐字节一致。第 1,643 条 `AlogUtil` 以
  正式的三个宿主能力绑定可完整输出。默认配置继续保留该记录的部分源码。
- 增补第 1,720–1,759 条默认导出，39 条完整。该段唯一拒绝是第 1,747 条
  `BeeLivePlayerHelper`（4851300）的 4852011，报告树放置约束失败。
- 证据位于 `build/review/switch-manager/` 的 `detailed.log`、
  `trace-tree-targets.log`、`boundary-baseline.log`、`nested-break-green.log`、
  `record-smoke.log`、`regression-ctest.log`、`default-1719-summary.json`
  以及 `default-1720-1759/manifest.json`。

## 条件语句前缀中的原生迭代放置（2026-11-23）

1. **根因是否共用。** `BeeLivePlayerHelper.parseMultiResolutionUrl` 在
   PC 386 获取迭代器。树构建将同一已选路径的前缀语句放入无条件子块，
   原生循环在该子块内，获取的原始阶段由父块消费。两块被赋予不同执行身份，
   构建和独立检查分别误拒。SDK O0/O2 的独立双循环样例重现两个拒绝点。
2. **哪里还会触发。** 后置谓词前的已验证语句前缀可以包含原生迭代、条件
   分支或普通循环。O0/O2 另复现构造器、嵌套分支、后续普通循环、首循环
   `break`/`continue` 和用户 `catch`。显式返回和 `for…in` 对照已在旧版
   完整导出。单循环的某些嵌套条件仍可更早拒绝于异常控制归属。
3. **哪些前提下可直接复用。** 子块必须来自原始控制证明指定的语句前缀
   或前向标签，且保持已验证的词法父级。选择性调用、短路、接收者、异常派发
   以及循环出口仍由原始事件校验。五种独立 O0/O2 样例通过 1,190 组
   Node 对照，检查跳过获取、getter 和类型转换的顺序、耗尽、关闭及其异常。
4. **是否由同一机制覆盖。** 构建复用已有的原生执行身份。校验用同一入口
   处理语句前缀和标签块，独立检查来源和词法父级后才继承。局部条件 arm、
   异常 handler 和循环体仍有各自的执行身份。验证索引按需建立，在方法内
   仅分配一次，空间与树的作用域数成正比。

- `BeeLivePlayerHelper.ets` 默认完整导出，SDK 通过语法解析。固定延迟导入
  对应的替代模块并使用 Node 检查用户清晰度、设备选择、默认回退和原始异常
  优先级，共 8 项。尚未执行真实 Ark 模块。Release 定向 CTest 32/34；两项
  失败分别在 `decision_prefix.cc:91` 和 `decision_selection_prefix_test`
  的 78 项变体处由未修改的树构建和校验实现复现。
- 前 1,759 条默认得到 1,749 条完整、9 条仅结构和 1 条部分输出。只有
  第 1,747 条从拒绝转为完整，5,247 份既有源码及位置文件逐字节一致。
- 追加第 1,760–1,959 条，195 条完整，5 条拒绝。该段首处拒绝是第 1,905
  条 `AntCaptchaClient`（4937760），方法 4938537 的 PC 838 成员调用。
- 证据位于 `build/review/bee-live/` 下的 `scope-flow.log`、
  `variant-matrix.log`、`fixture-final.log`、`sdk-parse.log`、
  `record-smoke.log`、`regression-ctest.log`、`regression-baseline.log`、
  `default-1759-summary.json` 和三个后续区间的清单。

## 调用参数选择前缀中的原生 await（2026-11-23）

1. **根因是否共用。** `AntCaptchaClient.verify` 在 PC 771 读取 callee，
   PC 799 挂起，PC 838 调用。恢复值参与短路测试，并可成为实参，因此现有
   唯一使用内联不能承载该值。选择前缀在已验证的正常通道和异常派发上拒绝
   保存 `await` 结果。独立 O0/O2 字节码的命名成员和计算成员调用复现同一
   `kPrefixEvent`，实际拒绝操作是 `ValueAwait`，没有 catch 暂存副本。
2. **哪里还会触发。** `||`、`??`、`&&`、三元测试、多个连续或嵌套
   `await`、两个选择实参、相邻普通求值及外层 `catch` 均可共享该路径。
   直接使用 await 和提前在成员读取前保存 await 的对照已能导出。挂起位于
   选中 arm、本地 catch 暂存副本、跨选择额外观察结果和生成器恢复仍有
   独立的准入或表示约束。
3. **哪些前提下可直接复用。** 已归一的 await 须无跨挂起的 catch 暂存
   副本。调用前缀须维持单入口、原始求值顺序、已保存的结果及同一异常派发。
   新增 2,860 组 O0/O2 对照检查接收者、计算键、选择惰性、恢复期间替换
   callee、then getter 或调用抛错、拒绝及调用异常。需要保留 catch 状态
   的独立 O0/O2 反例仍拒绝，证明该表示边界有效。
4. **是否由同一机制覆盖。** 相位通道持有挂起表达式的准入，普通操作数
   融合和调用选择前缀共用。前缀仍使用已有快照赋值、效果闭包及独立
   重放，保留 RHS 和每个消费位置的原始事实。

- `AntCaptchaClient.mjs` 默认完整导出并通过 Node 语法检查。Release 定向
  CTest 43/44，唯一失败在未修改的求值实现上同样发生于
  `guarded_reference_arms_test.cc:249`。四组固定编译家族的八份 ABC
  复验通过，共 5,986 组既有 Node 行为对照。
- 默认前 1,959 条为 1,945 条完整、9 条仅结构、1 条部分输出和 4 条拒绝。
  5,835 个既有源码及位置文件逐字节一致，只有第 1,905 条的清单变化。
  下一处拒绝位于第 1,929 条 `CaptchaDialog` 的方法 4953469。
- 证据位于 `build/review/ant-captcha/` 的 `prototype-real.log`、
  `exact-matrix.log`、`fixture-final.log`、`fixed-source.log`、
  `regression-ctest.log`、`regression-baseline.log` 及 `default-1959-summary.json`。

## 异常投影中的循环退出前缀（2026-11-23）

1. **根因是否共用。** `CaptchaDialog` 的异步回调 4953469 在原始 PC 474
   和 496 从同一个循环退出，两条路径先到 PC 498 执行词法写入，再到 PC 863。
   循环条件耗尽也到 PC 863，该位置另有循环外入边。异常投影已确定循环嵌套，
   旧实现把共享退出前缀的归属证明也限于带原始回边表的入口，因而留下两个
   候选续接。同步 `try` 及异步变体的 SDK O0/O2 编译独立复现了同类拒绝。
2. **哪里还会触发。** 三条入边汇入同一退出前缀、多个独立退出分支、外层
   用户 `try`、循环体内捕获后退出及包含 `await` 的循环都可遇到该问题。
   单条入边以及此次核对的 `while` 和 `for` 对照在旧版就可导出。是否需要
   收敛取决于完整入边和既有词法边界。
3. **哪些前提下可直接复用。** 退出前缀的入边须属于同一循环出口范围，且不
   越过独立入口、外部汇合、保留边或强制续接。图级用例验证外部入边拒绝、
   允许在共同续接处固定边界、拒绝跨越固定边界。用例覆盖 200/201 个拆分
   节点，400→800 时工作计数低于三倍。六个独立源码变体经 O0/O2 编译，
   共 1,008 组 Node 行为对照，验证副作用顺序、循环耗尽、外部绕行和异常派发。
4. **是否由同一机制覆盖。** 原始控制图与异常投影共用
   `ExtendLoopExitCorridors` 的入边归属证明。投影保存迭代器续接约束，
   发现循环和收敛出口时沿用它；前向控制校验从其投影读取同样的约束。
   投影中的词法嵌套保持固定。常规树路径仍独立校验区域。

- `CaptchaDialog.mjs` 默认完整导出，通过 Node 语法检查。Release 定向
  CTest 36/36，通过范围包括原生循环、前向控制、迭代器关闭与异步回归。
  独立样例执行了语义对照，应用记录仅验证导出和语法。
- 默认前 1,959 条为 1,946 条完整、9 条仅结构、1 条部分输出和 3 条拒绝。
  5,838 个既有源码及位置文件逐字节一致。只有第 1,929 条的清单变化，
  单条导出的产物与前缀重跑一致。下一处拒绝在第 1,932 条
  `APOneKeyStopManager` 的方法 4956653，原始 PC 29。
- 证据位于 `build/review/captcha-dialog/` 的 `fixture-red.log`、
  `regression-ctest.log`、`record/manifest.json` 和 `default-1959-summary.json`。

## 类字段初始化器继承模块槽证明（2026-11-23）

1. **根因是否共用。** `APOneKeyStopManager` 的方法 4956653 在 PC 27
   读本地模块槽 2，PC 29 将该值用作属性接收者。父方法 4956421 在
   PC 53 已完成槽 2 的写入，在 PC 112 创建初始化器。独立读取字段
   初始化器时没有交接这条模块槽证明，输入将接收者判为混合值。普通
   creator 的静态字段和带用户异常路径的 creator 在 SDK O0/O2 都能
   用不带 Hole guard 的枚举读取独立复现。
2. **哪里还会触发。** 同一问题可出现在独立读取的静态或存储型实例
   初始化器。含子函数的静态初始化器和构造器族已有模块槽交接。访问
   接收者上的 getter、用户 catch 创建类、类自身引用及闭包中的延后
   读取均纳入同一轮对照。
3. **哪些前提下可直接复用。** 只传入已验证、本文件同记录的真实创建
   位置之前必然初始化的槽集合。初始化槽可保存 `undefined`，因此保留
   提前访问此类值的属性异常。原生验证中未初始化的槽在两种词法捕获
   模式都保持拒绝，已有显式 guard 保持原路线。独立 O0/O2 样例共通过
   32 次 Node 行为对照。枚举的 JS 参照按 SDK 的运行时赋值和动态
   属性读取编写，保留 getter 顺序、异常值和后续写入的可见性。
4. **是否由同一机制覆盖。** `FunctionInput` 的词法捕获模式与模块
   槽初始化证明各自验证。普通和分阶段 creator 继续使用各自产生的
   同一份创建点槽集合。家族读取和独立字段读取共用分阶段交接，字段
   读入后用已有模块边界验证器核验真实创建身份及读证明。无需重新
   扫描父方法，也未改写词法 TDZ 判定。

- Release 定向 CTest 36/39。`class_initializer_composition_source_test`
  的 computed 反例在修复前二进制上同样失败。`class_initializer_file_test`
  和复用其二进制的 `static_fields_source_test` 仍在既有 Immersive
  第 395 行逻辑放置断言失败。
- 默认前 1,959 条仍为 1,946 条完整、9 条仅结构、1 条部分输出、3 条拒绝。
  5,841 个既有源码及位置文件逐字节一致。第 1,932 条通过原 PC 29 的
  值证明，接下来拒绝于方法 4956624 的 `CloseEntryError::kContinuation`。
  临时追踪定位到迭代器耗尽路径在 PC 355 有复制，关闭路径则经 PC 351
  的复制和 PC 353 的跳转。两路在 PC 357 汇合，求值推进到 PC 359，
  当前退出分析仍尝试到达耗尽路径上的 PC 355。
- 证据见 `build/review/one-key-stop/` 下的 `fixture-before.log`、
  `fixture-final.log`、`initializer-composition-before.log`、
  `regression-ctest.log`、`default-1959-summary.json` 和 `trace-next.log`。

## 迭代器关闭与耗尽路径的共同续接（2026-11-23）

1. **根因是否共用。** `APOneKeyStopManager` 方法 4956624 的关闭成功
   路径经 PC 351、353 到 PC 357，耗尽路径经 PC 355 到同一位置。
   旧的关闭入口推导遇到耗尽路径独有的寄存器复制就停止，因此无法识别
   两路的共同续接。独立源文件在 SDK O2 的 API 12 和 18 都复现了同一失败。
2. **哪里还会触发。** 普通与剩余参数、多个独立 `break`、带标签的
   `switch` 退出、外层绕行、返回值选择、箭头函数和回调中的 `for…of`
   都能产生同类路径。额外的 112 份 SDK 导出探针中，44 份原拒绝样例现可
   导出，52 份原通过样例仍可导出。16 份仍受独立的关闭所有权、完成端口
   或树校验约束。用户 `try/finally` 和部分外层嵌套循环仍有其他待解约束。
3. **哪些前提下可直接复用。** 从原始耗尽边沿无语言副作用、不可抛异常的
   跳转和寄存器传递到首个可达汇合。要求保留真实返回、抛错和关闭优先级，
   拒绝循环的纯传输路径。只寻找共同续接会误导出 `break` 前更新计数的
   样例，因为耗尽边的值复制覆盖了关闭路径的值。最终版本按两条路径分别
   放置复制，只有已证明属于该耗尽路径的复制和其 phi 输入可移动。
   原生用例验证移位寄存器、1/200/201/400/800 段复制及伪造退出见证拒绝。
4. **是否由同一机制覆盖。** 派发证明缓存共同续接，产生和复核共用同一
   推导。源码放置阶段使用一套原始边 phi 索引，已有关闭成功复制与新增的
   耗尽专用复制沿各自的原始边执行。树校验重新核对原始边及放置位置，
   保留真实的 IteratorClose 调用和异常边。

- `APOneKeyStopManager.mjs` 完整导出并通过 Node 语法检查。独立 SDK
  O0/O2 样例通过 2,160 组 Node 行为对照，覆盖副作用顺序、不同退出
  值、循环耗尽、`return` 缺失/非对象返回值，以及 getter、关闭调用和
  循环体异常。Release 定向 CTest 46/46。真实应用环境未运行。
- 默认前 1,959 条为 1,947 条完整、9 条仅结构、1 条部分输出和 2 条拒绝。
  5,841 个既有源码及位置文件逐字节一致。第 1,932 条是唯一发生变化的
  记录，单条导出与前缀复跑一致。下一处拒绝是第 1,950 条 `TrustedEngine`
  的方法 4963582，原始 PC 154。
- 证据见 `build/review/shared-iterator-exit/` 下的 `fixture-before.log`、
  `fixture-final.log`、`matrix-final.log`、`regression-ctest.log`、
  `record-final/manifest.json` 和 `final-1959-summary.json`。

## 迭代器私有复制的源码使用计数（2026-11-23）

1. **根因是否共用。** 第 1,950 条 `TrustedEngine` 的方法 4963582 在原始
   PC 154 生成关闭标志。规划时不计入两条已消除的寄存器复制，校验时则因
   它们已归为原生迭代器事件而重新计入。两次使用计数对同一个值提出了不同的
   临时变量要求。SDK 独立编译的 `for…of` 后参数展开在 O0 和 O2 均复现。
2. **哪里还会触发。** 普通函数及类方法、带 `var` 或 `const` 的迭代、
   剩余参数、`continue`、外层条件、调用端 `try/catch` 和成员调用均已验证。
   200 份 SDK 编译组合中，136 份由拒绝变为完整，48 份仍完整。带第二次数组
   展开的 8 份和带用户 `finally` 的 8 份分别停在独立的数组和关闭义务。
3. **哪些前提下可直接复用。** 迭代器证明须拥有原操作及其私有结果，值复制
   须可擦除。关闭路径的真实返回值仍需计算使用位置。试验中仅按协议归属跳过
   所有内部使用会破坏 `returnNullish/O2` 和 `continue-return-error/O2`，
   二者均用最终方案通过回归。
4. **是否由同一机制覆盖。** 公共 `IndexEvaluationUses` 在规划和校验时读取
   `IsForOfProjectedUse`。有完成端口时沿用已证明的协议使用与显式返回值输入，
   其余情况依据迭代器所有权与擦除证明排除私有复制，证据来自同一份迭代器计划。
   每个使用的检查为常量时间，无新增索引或数据流遍历。

- Release 构建成功，迭代器和完成路径 CTest 46/46。持久回归通过 2,592 组
  Node 对照，验证调用参数及接收者、迭代顺序、关闭和异常。136 份独立编译
  样例另通过 8,160 组 Node 对照，最终版本与对照所用产物逐字节一致。相邻的
  6 项 CTest 中 5 项通过。`literal_call_source_test` 在本次及修改前重建的
  基线均失败于第 1,139 行。
- 默认前 1,959 条为 1,948 条完整、9 条仅结构、1 条部分输出和 1 条拒绝。
  第 1,950 条是唯一状态变化，新增 mjs 通过 Node 语法检查。5,844 个既有
  源码、部分源码和位置文件保持逐字节一致。真实应用环境未运行。
- `BluetoothExtension` 是下一条拒绝记录，序号 1,956，方法 4969464
  单条复跑仍在求值规划报内存限制。临时探针显示该次规划收到 1,487,066
  字节可用额度，拒绝发生前求值阶段墙钟约 0.81 ms。证据见 `build/review/trusted-engine/`
  下 `accepted-1959-summary.json`、`matrix-accepted.jsonl`、
  `matrix-behavior.log`、`regression-ctest.log`、`literal-baseline.log`，
  以及 `build/review/bluetooth-extension/` 的 `profile.log` 和 `trace-budget.log`。

## 函数族归还已销毁的求值计划额度（2026-11-23）

1. **根因是否共用。** `BluetoothExtension` 内前 88 个方法结束时，求值计划
   已销毁，函数族额度仍扣留了 2,718,025 字节。方法 4969464 启动规划时仅
   收到 1,487,066 字节。普通和分阶段求值计划都由 `FamilyTrees` 的同一
   成员循环持有，因而共享这个生命周期问题。
2. **哪里还会触发。** 用 SDK 编译 16、32、64 个闭包的普通函数、带捕获异常
   的闭包以及类方法，分别检查 O0 和 O2。18 组默认额度样例的源码和位置表
   与修改前逐字节一致。64 个闭包的 6 组独立样例在收紧的相同记录额度下，
   旧版均报告内存限制，修复版均完整导出。
3. **哪些前提下可直接复用。** 计划的整个存活期都保留计费，校验和 ABI
   恢复结束后才归还。重试期间同时计入新旧计划，在替换销毁旧计划时归还其
   额度。后续成员仍计入保留的树、流和捕获产物。6 组临界样例分别再降低
   4 KiB，均收到实际资源拒绝。累积工作计费继续保留。
4. **是否由同一机制覆盖。** 同一 `FamilyTrees` 成员作用域覆盖普通和分阶段
   路径。沿用第 586 条确立的原则，在产物销毁或转交时归还私有临时存储。
   这次处理的是求值计划所有者，树和流校验的临时额度仍有待核对。

- Release 构建通过，函数族、类、构造器、迭代器和模块相关 CTest 70/70。
  18 组 SDK 样例通过 2,688 组 Node 对照，验证闭包效果、捕获、参数和异常行为。
- 默认前 1,959 条仍为 1,948 条完整、9 条仅结构、1 条部分输出和 1 条拒绝。
  全部 5,847 份既有源码、部分源码及位置文件逐字节一致。第 1,956 条 `BluetoothExtension`
  的方法 4969464 通过求值及树构建，当前首个内存拒绝转到方法 4968855，记录
  仍拒绝。该方法的 247 个操作进入求值规划时有 2,968,500 字节余额，内部
  `TreeStructureError::kResourceLimit` 映射为求值资源拒绝。将记录额度
  加倍的诊断试验走完树构建后仍在打印时报告内存不足。
- 证据见 `build/review/bluetooth-extension/` 下的 `trace-family.log`、
  `trial-eval-release.log`、`compact-budgets.jsonl`、`generated-families-behavior.log`、
  `regression-ctest.log`、`candidate-1959-comparison.json`、`trace-limit-site.log` 及
  `diagnostic-double-record-output/manifest.json`。

## 树流校验归还选择分析临时存储（2026-11-23）

1. **根因是否共用。** `BluetoothExtension` 方法 4968855 在字面量字段
   森林检查前只剩 36,640 字节，下一次请求 245,024 字节。向前追查发现
   先前方法的树流把条件选择分析及结构校验的临时存储计为保留产物。
   在扩大记录额度的定位运行中，97 次树流核验累计有 39,744,661 字节
   来自选择分析。候选区域和索引只存活于同一份 `FlowCheck`。
2. **哪里还会触发。** 36 组独立 SDK 样例覆盖 16、64、128 个闭包，普通
   函数与类方法，以及条件表达式、空值合并和组合表达式的 O0/O2 编译。
   4 组在默认额度下由内存拒绝变为完整，14 组原有完整产物逐字节一致。
   其余 18 组仍在读取、树构建或族校验时报资源限制，保留相应诊断。
3. **哪些前提下可直接复用。** 只有已销毁的选择候选、索引及结构校验
   临时存储可退回，实际源码树和经验证的树流证据继续计费。新增原生断言
   核对保留容量包含源码树，并验证仅提供保留容量时，带异常路径的独立
   校验仍拒绝。工作计费与现有额度沿用原策略。
4. **是否由同一机制覆盖。** 普通和分阶段校验共用 `VerifyFlow`，统一
   报告核验用量和已释放容量。语义核验和构建交接消费这份报告，覆盖普通
   方法、异常路径及迭代器草稿。该变化只在已有所有权交接处扣除已销毁
   存储，使用常量大小的记账状态。

- `BluetoothExtension.mjs` 在默认额度下完整导出，且通过 Node 语法检查。
  单条与顺序复跑产物一致。124,047 字节源码及两份位置文件，与使用
  152、160、192、256、320 MiB 诊断额度的五组完整产物逐字节一致。
  独立 SDK 样例通过 6,912 组 Node 行为对照，真实应用环境未运行。
- Release 构建通过。定向 CTest 85/86。`phased_liveness_test` 在
  `kDynamic1202` 的 `kCallable` 样例中于绑定阶段收到 `BindingPlan`，
  测试期望 `BindingError`。LLDB 确认失败发生在进入树流校验之前。
- 默认前 1,959 条为 1,949 条完整、9 条仅结构和 1 条部分输出，
  5,847 份既有源码、部分源码和位置文件逐字节一致。第 1,956 条是唯一
  状态变化。另验证第 1,960 至 2,000 条，35 条完整、6 条拒绝，33 份 mjs
  通过语法检查。下一条拒绝是第 1,963 条 `Bluetooth` 的方法 4973172，
  原始 PC 517，评估失败义务 `kLiteralStagedStorage`。
- 证据见 `build/review/bluetooth-extension/` 下的 `trace-selection.log`、
  `trace-tree-flow.log`、`selection-families.jsonl`、
  `selection-families-behavior.log`、`tree-flow-verification/` 及
  `tree-flow-1959-comparison.json`。

## 保留条件表达式已有的结果（2026-11-23）

1. **根因是否共用。** 第 1,963 条 `Bluetooth` 的方法 4973172 在 PC 228
   等待结果，PC 539 使用保存值作分支条件，两条分支在 PC 579 汇合并定义
   对象字段。PC 517 是包含该对象的数组分配。共有条件前缀分析已识别
   PC 539 的区域，但此前只有特定字面量分支或成员调用可以保留不相邻的条件
   根。已存储值在原分支可用的证明也适用于这里。独立复现的 `guarded-codec`
   仍报相同的字面量存储诊断，其捕获读取在更早的候选发现阶段留下缺口。
2. **哪里还会触发。** 204 组 SDK 编译件跨 API 12/18 与 O0/O2。覆盖保存值、
   交错调用、try 外计算、外围守卫、异步及导入绑定。56 组由拒绝变完整，
   原 140 份完整源码与两类位置文件逐字节一致。8 组继续报告捕获读取或
   动态键相关的独立缺口。
3. **哪些前提下可直接复用。** 保留的根须拥有语言值存储，并经原始分支处的
   Commit 可用性检查。移动的后缀仍验证原始顺序和异常范围，成员引用仍有取值
   时间约束。新固定回归对比 try 内外、`await` 拒绝、守卫跳过分支、字面量
   描述符、导入对象接收者以及未选分支不求值。原版复现拒绝，新版通过
   1,120 组源程序与生成源码行为对照。
4. **是否由同一机制覆盖。** `OperandSelections::PredicatePrefix` 使用同一份
   存储与可用性证明，移除对分支产物种类的限制。成员引用、分支和字面量验证
   继续各自校验所属效果。发现和独立复验共享这套条件。旧字面量分支、前置
   成员引用和调用参数含 `await` 的代表回归通过。

- 默认前 2,000 条为 1,985 条完整、9 条仅结构、1 条部分输出、5 条拒绝。
  第 1,963 条是唯一状态变化。新生成及本段后续 34 份 mjs 通过语法检查。
  5,955 份既有产物中有 5 份源码文本变化，位置文件一致。两份为临时名称
  调整，三份调整条件表达式的布局，提取真实输出方法的 960 组 Node 前后行为
  对照一致。该次定向运行耗时 126.16 秒、峰值 RSS 267,943,936 字节。
- Release 定向 CTest 126/135，另 9 项在 `5388c354` 基线上复现。实编译
  套件以当前构建运行 49/49，基线也为 49/49。真实应用环境未运行。
- 下一条拒绝为第 1,971 条 `BluetoothRemoteGATTService`，方法 4976660 的
  循环退出控制。跟踪定位到异常投影下 `ResolveLoopExits` 的共同续接检查。
  独立 SDK 样例中，内层循环耗尽后直接退出外层的受保护布局可复现，普通
  路径及回到外层循环的对照样例完整。下一步需核对两条循环的支配与词法父级。
- 证据位于 `build/review/bluetooth-record/` 的 `trace-prefix.log`、
  `snapshot-fixed-matrix.jsonl`、`snapshot-2000-comparison.json`、
  `snapshot-2000-artifact-changes.diff`、`verified-regression-ctest.log`、
  `baseline-regressions.log` 和 `compiled-sources-after.log`。

## 受保护区域内仅在退出路径执行的循环（2026-11-23）

1. **根因是否共用。** 第 1,971 条 `BluetoothRemoteGATTService` 的方法
   4976660 中，内层循环耗尽后直接到达外层的续接点，其路径不回到外层循环头。
   森林发现两个自然循环，外层退出被分成公共续接与内层入口。普通控制已有
   支配关系嵌套推导，异常投影因为缺少普通回边表而跳过它。原校验也只接受初始
   自然循环父级。两处均需消费同一份退出与父级证据。
2. **哪里还会触发。** SDK O0/O2、API 12/18 的 36 组变体覆盖 `for`、
   `while`、提前 `return`、标记 `break`、保护范围、`await` 和退出前效果。
   28 组保护布局由拒绝变完整，8 组普通布局或回到外层的对照仍完整。
   5,400 组 Node 对照检查实际路径、异常对象、调用顺序与汇合回调。
3. **哪些前提下可直接复用。** 候选父级须支配目标头并与已知词法祖先兼容，
   退出及独立入口需重新核对。原生测试调换自然循环编号、携带独立 handler
   的外层作用域，并拒绝篡改退出目的地或绕过外层的独立入口。固定 SDK 回归
   加入受保护循环与 `await` 的组合，原版拒绝，新版通过 576 组行为对照。
4. **是否由同一机制覆盖。** `ResolveLoopExits` 统一推导支配关系与出口。
   使用原图的支配顺序，词法父级变更时复用同一拓扑重排并映射入口作用域。
   异常校验只在发布的循环映射有变时重放推导，随后独立核对每条原始边。
   多个连续退出循环叠加外层标记 `break` 时还有一个缺口。父循环随后获得的
   续接前缀可能改变子循环早先的出口归属，见 `sequential-loop-with-outer-break.js`
   和 `trace-multiple-nesting.log`，仍保留控制流拒绝。

- 默认前 2,000 条为 1,986 条完整、9 条仅结构、1 条部分输出和 4 条拒绝。
  本次只改变第 1,971 条的状态。5,958 份既有源码、部分源码和位置文件逐字节
  一致，35 份 mjs 通过语法检查。定向运行耗时 152.86 秒，峰值 RSS
  272,924,672 字节，同期执行了构建和回归任务。
- Release 定向 CTest 144/154，其余 10 项均在修复前基线上复现，
  实编译套件 49/49。下一条
  拒绝为第 1,977 条 `ConvertUtils`，方法 4979376 原始 PC 112，求值快照
  所有权验证失败。独立 SDK 样例的普通函数在 20 组编译件复现，同表达式放在
  `try` 中的 20 组对照完整。
- 证据位于 `build/review/bluetooth-remote-gatt-service/` 的
  `loop-snapshot-2000-comparison.json`、`loop-regression-final.log`、
  `loop-nesting-baseline-final.log`、`loop-nesting-fixed.log` 和
  `loop-layouts-fixed.jsonl`。下一条的证据位于 `build/review/convert-utils/`。

## 选择表达式中字面量的快照读取顺序（2026-11-23）

1. **根因是否共用。** 第 1,977 条 `ConvertUtils` 的方法 4979376 在 PC 112
   保存调用结果，PC 118 读取长度。在 PC 132 的分支中，PC 141 读取同一值
   以求数组元素。快照校验把数组子表达式当作独立根，在遍历合并后的分支
   之前先枚举 PC 141。旧的选择顺序证明已识别分支，还缺少字面量子成员归属。
2. **哪里还会触发。** 普通函数中，普通调用、调用链、带捕获的箭头参数、
   无捕获箭头和传入回调都在 API 12/18、O0/O2 复现，20 组由拒绝变完整。
   20 组 `try` 对照原已完整，源码和两类位置文件共 60 份逐字节一致。
   固定回归涵盖数组中对象、对象中数组、数组作为选择分支再传给调用，
   并复验既有快照用例。原版拒绝，新版通过 1,120 组行为对照。
3. **哪些前提下可直接复用。** 仅将在已校验字面量计划中归属明确的定义与
   嵌套操作随表达式遍历。保留原先的独立语句和内部游标。验证 getter 抛错、
   接收者、只求值被选分支、原调用次数及可观察顺序。
4. **是否由同一机制覆盖。** `OrderedUses` 通过同一遍历消费选择分支、原生
   数组和对象的所有权。它沿既有 `LiteralPlan` 的定义与嵌套输入读取，保持
   快照的初始化检查。附到表达式的操作必须在该遍历中实际到达。

- 默认前 2,000 条为 1,987 条完整、9 条仅结构、1 条部分输出、3 条拒绝。
  只有第 1,977 条改变状态，5,961 份既有产物逐字节一致，36 份 mjs 通过
  语法检查。定向运行耗时 131.01 秒，峰值 RSS 268,926,976 字节。
- 实编译套件 49/49。Release 定向 CTest 165/179，13 项既有失败，另 1 项
  因依赖的既有失败未运行。额外对比 `snapshot_optional_test` 和
  `eager_snapshot_test` 的基线，分别在位置检查和原快照数量断言处复现。
- 下一条是第 1,981 条 `PermissionUtils`。`checkBluetoothPermissionAsync`
  在 PC 193 以 `defineclasswithbuffer` 创建局部类。该类的创建与布局证明
  已通过，类成员需求准备过程仍在 `kClassNestedPreparation` 拒绝。独立
  SDK 样例中，公有类的方法仅创建一层局部类可恢复，两层嵌套在四个编译配置
  复现同一原因。已支持的 class-self 初始化路径有后代准备工作栈，需继续
  核对普通类成员的捕获、绑定与发布是否能复用。
- 证据位于 `build/review/convert-utils/` 的 `trace-big.log`、
  `composed-baseline.log`、`composed-fixed.log`、`variants-fixed.jsonl`、
  `snapshot-2000-comparison.json` 和 `snapshot-regression-ctest.log`。
  下一条的证据位于 `build/review/permission-utils/`。

## 普通类成员的嵌套类捕获与归属（2026-11-23）

1. **根因是否共用。** 第 1,981 条 `PermissionUtils` 的成员 4981228 和
   4981257 分别在原始 PC 193、86 创建局部类。创建点和布局均可识别，普通
   类成员的需求准备在解析下一层时拒绝。静态初始化器的 `member_nested`
   回归已证明同类跨层捕获，普通类成员此前没有接入其工作栈。
2. **哪里还会触发。** SDK API 12/18、O0/O2 下，40 个变体从拒绝变为完整，
   覆盖实例成员、同级类、三层捕获、共享可变变量、名称遮蔽、全局名碰撞、
   `try`、`await` 和类名递归。40 个变体执行生成源码，与原源码的返回值和类名
   对照一致。另一组的 32 个先前已完整的普通或类成员变体保留 96 份逐字节相同的
   源码和位置产物，4 个多层 `classInInnerClass` 变体由拒绝变完整。
3. **哪些前提下可直接复用。** 工作栈使用原始创建点和已准备的函数族，将后代
   的词法需求逐层传回。只有实际创建者的存储和位置均能满足需求时才绑定。
   `nested_class_capture_cli_test` 实编译检查静态和实例成员中的多层读写、共享与独立
   状态、同级分支、全局名保留，以及晚初始化前的读写均抛出 `ReferenceError`。
   提前返回导致同名局部变量永远没有初始化的反例，在四个编译配置中保留拒绝。
   该路径的最早叶因是 `ScopeError::kInitialization`。它需要在源码中表达
   逃逸后仍未初始化的正确词法单元，不能使用同名外层单元。
4. **是否由同一机制覆盖。** 静态初始化器与普通类成员共用
   `ClassFamilyInputs` 和 `PlaceNestedClassOwners`。工作栈从叶到根合并需求，
   再按各创建点绑定。归属范围由同一份子树计数分配，发布前核对实际拥有者。
   普通成员共享排序后的自由名称索引，避免在每层重扫后代的图。
   旧 `member_nested`、`initializer_nested` 和相关写入、超时测试已复验。
   带实例字段的 4 个拒绝已进入独立的构造器求值缺口，移去外层类后同样复现。
   另记录更深静态初始化器的调用帧、普通闭包创建局部类的 `kClassCaptureRequirements`
   前置拒绝及 `for…of` 中的保留成员调用引用，分别见 `tdz-probes/initializer.js`、
   `matrix/functionThenClass.js` 和 `tdz-probes/loop.js`。

- 前 2,000 条为 1,988 条完整、9 条仅结构、1 条部分输出、2 条拒绝。只有
  `PermissionUtils` 改变状态，5,964 份既有产物逐字节一致，37 份 mjs 通过语法
  检查。真实输出的 Node 模拟运行检查两份回调的捕获隔离、能力缺失路径及热修复守卫。
  定向运行耗时 118.60 秒，峰值 RSS 262,881,280 字节。
- Release 定向 CTest 42/46，4 项失败在 `d859ba72` 基线上复现。固定实编译
  套件 49/49。`heritage.abc` 的隐式派生构造器在基线已完整，更新旧断言以验证
  转发实参。证据位于 `build/review/permission-utils/` 的 `snapshot-2000-comparison.json`、
  `nested-runtime.log`、`trace-worklist-details.log`、`permission-utils-smoke.log`、
  `worklist-regression.log`、`baseline-class-regressions.log` 和 `compiled-sources.log`。
- 下一条为第 1,993 条 `Bundle2HAppDelegate`，方法 4989388 原始 PC 763。
  原始 PC 721 保存接收者，PC 727 取成员，参数经 PC 738 和 756 两个判断。
  两条短路路径分别产生 `false`，都汇入调用参数。跟踪显示参数选择分支 247、
  255 未进入分阶段选择候选，属性读取因此留在独立根。当前条件链发现要求各测试
  的短路边指向同一个块。这一布局有不同的写回块和同一个参数汇合。
  API 12/18、O0/O2 下的 84 组参数变体中有 28 组复现调用拒绝，56 组完整，
  其中 28 组普通函数对照全部完整。证据位于 `build/review/bundle2h-app-delegate/`
  的 `method-4989388-isa.txt`、`repro.jsonl`、`trace-big.log` 和
  `trace-nested-or-async-O2-api18.log`。

## 分阶段嵌套选择的谓词与保留值（2026-11-23）

1. **根因是否共用。** 第 1,993 条 `Bundle2HAppDelegate` 的内层分支 255
   已发现参数 phi 的两条输入，外层分支 247 补齐第三条。属性读取 252 同时
   供内层谓词和保留值边使用。旧嵌套路径发现只传入标量谓词，谓词归属索引
   因缺失该 phi 边而无法把读取交给内层选择，随后成员引用 243/259 校验拒绝。
   实编译的 `nested-or`、`conditional` 和 `try` 变体复现了这项前置缺失。
2. **哪里还会触发。** 共 116 组 API 12/18、O0/O2 变体，原先 56 组完整，
   现为 96 组。新覆盖三层和多出口、不同短路结果、计算属性名、两个实参、
   实参内 `await` 和后续闭包捕获。原 56 组的 168 份源码与位置表逐字节一致。
   几何规模 2/4/8/16/32/64/100/200/201 个条件均完整，200 与 201 条件
   的单次导出观察为 112.13 和 105.35 ms。
3. **哪些前提下可直接复用。** 该读取的原始观察须经现有反向使用方程归到同一
   选择，嵌套路径须覆盖各自的原始 phi 边。`await_selection_arguments_source_test`
   共 7,900 次行为对照，检查 getter 顺序、原接收者、短路不读、属性键转换和
   异常身份。不同短路结果的对照保留 `null`、`0` 和实际选中值。额外 12,580
   次对照包含多出口、实参暂停和结果闭包。
4. **是否由同一机制覆盖。** 嵌套路径发现将未裁剪的候选交给现有
   `IndexPhasePredicatePrefixes`。分阶段选择域使用与 `OperandSelections`
   一致的谓词和 phi 所有权；标量域继续只使用标量谓词。位置、求值次数、异常
   和最终源码流仍独立校验。旧 `nested_reference_selections` 和普通调用对照
   已复验。16 个 O0 变体仍拒绝，分别涉及内层结果通过独立中间 phi 后再交给
   外层，以及提前取得 callee 后存在尚未合并的谓词事件（`kPrefixEvent`）。
   4 个逗号左侧含独立调用的变体仍缺少该事件可嵌入对应分支的证明。代表输入与
   定位在 `fixed-paths-nested-or-async-O0-api18.log`、
   `fixed-paths-and-async-O0-api18.log` 和 `extras/effect.js`。

- 前 2,000 条为 1,989 条完整、9 条仅结构、1 条部分输出、1 条拒绝。只有
  `Bundle2HAppDelegate` 改变状态，5,967 份既有产物逐字节一致，38 份 mjs
  通过语法检查。定向运行耗时 140.15 秒、峰值 RSS 274,448,384 字节。
- 固定实编译套件 49/49。Release 定向 CTest 81/90，8 项失败在 `9ef28dc4`
  基线上复现，另 1 项因依赖的失败未运行。证据位于
  `build/review/bundle2h-app-delegate/` 的 `snapshot-2000-comparison.json`、
  `scope-repro.jsonl`、`extra-fixed.jsonl`、`scale-probe.log`、
  `after-await-final.log`、`check-extras.log`、`phase-selection-regression.log`
  及 `baseline-phase-tests.log`。
- 下一条为第 1,997 条 `Bundle2HNativeModule/index`，实体 4993085，
  方法 4993725 在 PC 516 分配数组，PC 522 首次写入时需要 catch 快照。
  原生字面量融合在此返回 `LiteralError::kObserved`。API 12/18、O0/O2 的
  独立数组和同一方法两次创建数组共 8 组复现；对象、缓冲数组和无需该快照的
  对照保持完整。试验保留分段写入后，现有全图支配检查确认 PC 544 的最终写入
  先于三个真实异常观察。此后拒绝移到 `kLiteralStagedStorage`，需要证明分阶段
  数组的独立存储、写入与快照能一起发布。该记录仍拒绝。证据位于
  `build/review/bundle2h-native-module/` 的 `trace-copies.log`、
  `literal-repro.jsonl` 和 `trial-exception.log`。

## 原生字面量的异常快照与完成后的观察（2026-11-23）

1. **根因是否共用。** 第 1,997 条 `Bundle2HNativeModule/index` 的方法
   4993725 在 PC 516 创建不抛出语言异常的数组，PC 522 开始执行有异常边的
   自有元素写入。旧字面量检查因首个抛出点含有 `catch` 暂存而拒绝。数组内
   的抛出点实际需要同一快照。API 12/18、O0/O2 下，单次和两次创建数组的
   8 组变体复现。只放开字面量验证会生成错误源码，`next()` 抛出时，旧的
   输出路径会让处理器读到 `undefined`，而原程序已经更新了状态。
2. **哪里还会触发。** 复验单个字面量、顺序创建、嵌套字面量、读到完全初始化
   数组的异常路径、数组原型存在索引 setter，以及模块守卫在字面量之前和
   之内分别触发 TDZ。32 个 SDK 变体从 20 条完整增至 28 条，原有 60 份源码
   与位置产物逐字节一致。另检查 8/16/32/64/100/200/201 个元素，不同抛出
   点观察到的状态、异常身份和元素求值顺序均符合预期。200 和 201 元素的
   单次导出为 86.69 和 86.47 毫秒。
3. **哪些前提下可直接复用。** 抛出点须派发到同一处理器、要求相同快照，且
   暂存值在表达式实际入口已可用。异常观察发生在原抛出指令的 `Before`，
   必须由最后一次写入的 `Commit` 支配。真实方法的 PC 544 先于 PC 553、
   559、563 三个异常观察。`literal_catch_snapshots_source_test` 的 1,152 次
   对照检查异常身份、状态、求值顺序、数组元素描述符和原型 setter。初始化
   中途修改处理器读取的状态时，两个快照不同，四个编译配置继续在
   `kLiteralStagedStorage` 拒绝。跨保护边界的数组变体仍由树流校验拒绝。
4. **是否由同一机制覆盖。** `BuildLiteralEventView` 提供原始事件归属，
   `BuildExceptionCopyEmission` 负责选入口、验证快照、证实值可用性并逐条
   记录原始边覆盖，写入完成后的观察沿用 `EffectOrder`。新增入口只用于分配
   本身没有异常端口而初始化吸收了暂存点的字面量。有原始异常端口的分配
   继续由现有路径处理。早期试验扩展到这类分配时改变了三条旧记录的产物，
   收回该扩展后逐字节一致。非一致快照仍需能够表达阶段间原生自有元素写入
   的源码表示，普通索引赋值会改变原型 setter 行为。

- 前 2,000 条为 1,990 条完整、9 条仅结构、1 条部分输出。只有第 1,997 条
  改变状态，5,970 份既有源码与位置产物逐字节一致，39 份 mjs 通过语法
  检查。定向运行耗时 122.83 秒，峰值 RSS 为 266,387,456 字节。
- 固定实编译套件 49/49。定向 CTest 20/22，`literal_arm_view_test` 和
  `literal_plan_test` 在 `d673fb75` 同一断言失败。模块字面量回归增加了
  分配前读旧快照、初始化中读新快照的 TDZ 检查。证据位于
  `build/review/bundle2h-native-module/` 的 `final-snapshot-2000-comparison.json`、
  `final-native-matrix.jsonl`、`literal-catch-final.log`、`scale-catch.log`、
  `final-native-catch-ctest.log`、`baseline-native-tests.log` 和 `scoped-compiled-sources.log`。
- 第 2,001–2,050 条定向导出为 47 条完整、3 条拒绝。按顺序下一条为
  第 2,006 条 `NativeComponent/index`，实体 4999636，方法 5000010。
  PC 358 读取最终调用的成员，PC 477 才调用。中间有第二个属性读取和两个
  列入选择计划的实参分支。32 组单独和嵌套调用的 SDK 对照均完整，尚未复现
  真实方法中使成员读取成为独立根的条件。证据见
  `build/review/native-component/` 的 `method-5000010-isa.txt`、
  `trace-big.log` 和 `repro.jsonl`。

## 正常结果保存复用已证明的成员引用（2026-11-23）

1. **根因是否共用。** 第 2,006 条 `NativeComponent/index` 的方法 5000010
   在 PC 358 读外层 callee，PC 477 调用。外层参数经过两个选择及 PC 450、
   458 的内层调用和两次加法。选择计划已将操作 153 绑定到调用 177 的 callee
   使用 180。组合阶段却因它已有选择归属拒绝已绑定的操作数，拒绝经 177、180、
   181、184 传到 187。原接收者和 callee 存在，缺口在两个阶段交接
   同一个使用位置。实编译的 `moduleCatch` 和 `catchRethrow` 的 O2 版本
   复现此限制。
2. **哪里还会触发。** 40 个 SDK 变体覆盖 API 12/18、O0/O2、导入和局部
   接收者、短路后续调用、受保护调用及 `catch` 后续接着调用。30 组原本完整，
   修复后 34 组完整，90 份既有源码与位置产物逐字节一致。余下 6 个 O0
   拒绝仍没有提交同一套选择证明。`moduleNest` 和 `catchRethrow` 的跟踪出现
   `kScope`，`moduleCatch` 的最终组合只见普通汇合，没有已提交的选区。
3. **哪些前提下可直接复用。** 必须存在同一个原始 `UseId` 的已验证内联
   引用。组合继续检查该事件的实际顺序、值可用性和异常快照。新增 176 组
   行为对照覆盖 getter、早退、`?.` 的空值短路、`||` 的假值回退、迭代、
   字符串求值和异常身份。第一实参替换接收者属性后，调用必须仍使用先前
   取得的函数和原接收者。修改前的 `protectedCall` 拒绝，修改后通过。
4. **是否由同一机制覆盖。** 选择计划继续负责生成与验证 `phase_references`，
   正常结果保存的 `Composition` 在已完成的选择计划上复用同一份引用证据，
   `VerifyResultSavedExpressions` 重走同一事件证明。初始放置仍以独立
   的选择前缀和引用归属为边界。把交接提前的试验让 `MarsDataJson` 的正常保存
   验证在 `EvaluationError::kOrder` 失败，并改变 `AntCaptchaClient`、
   `APOneKeyStopManager` 的产物。保留已完成计划作为交接边界后，这三条的
   定向产物恢复逐字节一致。初始放置合并多个选择计划的约束仍单独跟踪。

- 前 2,050 条为 2,038 条完整、9 条仅结构、1 条部分输出、2 条拒绝。
  仅第 2,006 条改变状态，6,114 份既有产物逐字节一致，85 份 mjs 通过语法
  检查。前 2,000 条导出耗时 125.05 秒，峰值 RSS 262,144,000 字节；随后
  50 条为 13.16 秒和 151,977,984 字节。替换平台导入后，实际记录通过
  `register` 与 `genWidgetCreators` 的求值顺序、接收者、缓存和异常冒烟检查。
- 定向 CTest 10/10，固定实编译套件 49/49。证据位于
  `build/review/native-component/` 的 `interval-big.log`、`composed-red.log`、
  `module-final.jsonl`、`o0-moduleCatch.log`、`affected-big.log`、
  `final-2000-comparison.json`、`final-2001-2050-comparison.json`、`record-smoke.log`、
  `final-reference-ctest.log` 和 `final-compiled-sources.log`。
- 下一条为第 2,036 条 `CSWalletImageDownloadHandler`，方法 5018256。
  PC 371 创建数组，PC 377 的第一个元素求值事件因需要 `catch` 暂存被
  `ArrayInitializationError::kCatchStaging` 拒绝。该数组用于 PC 413 的展开
  与 PC 424 的 `APPLY`。跟踪显示数组内 PC 377–418 的八个抛出点都要求
  同一快照。与第 1,997 条共享快照归属义务，此次更早在展开数组初始化证明
  中失败。28 个 SDK 变体中，16 个保护内字面量和调用展开复现，8 个无保护的
  对照完整，4 个中途改变状态的变体进入独立的 `kSharedOperand`。只在试验
  构建放开暂存门槛后，真实记录和 16 个同因变体仍在源码变量投影拒绝；真实
  记录的 `PlanBindingInitializers` 报 `kOwnership`。证据位于
  `build/review/cs-wallet-image-download/` 的 `instructions.txt`、`trace-big.log`、
  `trace-vars-big.log`、`repro-baseline.jsonl` 和 `repro-trial.jsonl`。

## 数组展开的共享异常快照与私有游标（2026-11-23）

1. **根因是否共用。** 第 2,036 条的展开初始化和第 1,997 条的原生字面量
   需要同一项证明。非抛出分配吸收的抛出点必须在合法的源表达式入口共享
   快照。前者在 `ArrayInitialization` 提前拒绝。试验放开这一处后，变量
   投影在 PC 418 的 `.length` 停止。它是已验证的私有数组游标，源码没有
   独立的抛出动作；普通迭代、成员读取和调用仍有实际抛出点。
2. **哪里还会触发。** 72 个 API 12/18、O0/O2 变体由 8 条完整增至 52 条，
   原有 24 份产物逐字节一致。新增覆盖混合元素、两次展开、直接和计算成员
   调用、普通 `length` getter、`for…of` 内调用展开，以及 `try/catch/finally`。
   `literal_catch_snapshots_source_test` 的 3,840 组新对照检查迭代、接收者、
   外层迭代器关闭、抛出身份、快照及原型迭代器读取。`finally` 副本抛错有一项
   SDK 源码与字节码差异。四个配置均把两条返回路径的清理副本放在仍受保护
   的范围内，抛错会走向下一处理器。此场景的测试预期来自原始异常边，其他
   场景使用 Node 运行原始 JS 对照。
3. **哪些前提下可直接复用。** 初始化的效果顺序、数组私有、游标用途、同一
   处理器和同一快照均由现有证明核对。写入、取值、展开及调用继续验证实际
   派发和暂存定义。中途更新状态的四个展开反例保留 `kSharedOperand`。
   余下 16 个拒绝来自嵌套对象的字面量归属、条件展开输入、完成数组由后续
   异常观察和暂停点的阶段边界，分别有独立变体和叶因记录。
4. **是否由同一机制覆盖。** 数组初始化复用第 1,997 条的公共暂存计划；
   `VerifyArrayInitializations` 成功后才将私有游标证明交给 `OriginalFlow`。
   普通异常、转发和迭代器关闭共用该不可抛出证明，并保留其它异常边和对应
   的处理器状态。`for…of` 的四个变体在加入关闭路径的证明消费后才完整。
   核对本轮测试的 `length` getter 仍然可抛且能读取正确快照。

- 前 2,050 条为 2,039 条完整、9 条仅结构、1 条部分输出、1 条拒绝。
  仅第 2,036 条改变状态，6,117 份既有产物逐字节一致，86 份 mjs 语法检查
  均通过。前 2,000 条耗时 126.30 秒，峰值 RSS 为 260,276,224 字节；随后
  50 条为 15.20 秒和 152,600,576 字节。通过替代平台导入验证真实 `isApng`
  的数据样本、原方法读取顺序、单次迭代和异常处理。
- 定向 CTest 13/13，固定实编译套件 49/49。证据位于
  `build/review/cs-wallet-image-download/` 的 `trace-stage-big.log`、`repro-final.jsonl`、
  `extra-final.jsonl`、`finally-*-isa.jsonl`、`final-2000-comparison.json`、
  `final-2001-2050-comparison.json`、`final-ctest.log`、`spread-differential.log` 和
  `record-smoke.log`。
- 第 2,046 条 `B2HEventChannelUtil`（5032140），方法 5032595，是这段的
  下一条拒绝。`EvaluationError::kOrder` 来自 `VerifyPhaseCompositions` 对
  求值计划的重放。PC 335 的词法读取（操作 135）安排为内联，但同时落在
  普通组合重放的排除索引中，导致重放拒绝。
  证据位于 `build/review/b2h-event-channel/` 的 `instructions.txt`、
  `lldb-order.log` 和 `order-big.log`。

## 求值组合证明的根归属移交（2026-11-23）

1. **根因是否共用。** 第 2,046 条 `B2HEventChannelUtil` 的方法 5032595
   中，普通组合先登记调用根 167，随后词法守卫组合为同一个根吸收 PC 335 的
   词法读取与第一实参。计划仍保存普通根 167，普通重放进入已交由守卫证明
   处理的读取后返回 `EvaluationError::kOrder`。另一个守卫组合根 37 与这次
   接管独立。缺口是组合更新后根归属没有移交，可见于一般的内联组合扩展。
2. **哪里还会触发。** 48 个实编译变体覆盖 API 12/18、O0/O2、导入或局部
   callee、命名与计算属性、`||`、`??`、catch 返回和迭代器关闭后的 catch。
   22 组原本完整，现为 34 组，66 份既有产物逐字节一致。14 个 O0 变体仍拒绝。
   `caughtImported` 的 O0 跟踪显示守卫组合只证明了独立的较早实参，调用的
   最终组合没有取得该实参的归属。它尚未到达本次处理的重放阶段。
3. **哪些前提下可直接复用。** 新组合必须实际覆盖旧根，操作数、暂停、异常
   边和选择条件均通过现有证明。新增 448 组行为对照检查捕获初始化前后的
   `ReferenceError`、第一实参更换 callee 后的接收者保持、默认值、字符串
   转换、用户异常和原迭代器关闭。单测注入同时登记的普通根与守卫根，验证
   仍会拒绝非法双归属。
4. **是否由同一机制覆盖。** `Composition::Build` 的原有可达集合提供真实
   覆盖。普通与守卫组合共用 `MergeRoots`，保留未覆盖根，只发布已有完整
   证明的根。守卫组合通过选择验证后才接管实际覆盖的普通根，失败的试验恢复
   原计划。确定归属时复用现成集合，不再遍历表达式图，根列表按序合并。

- 前 2,500 条为 2,479 条完整、9 条仅结构、1 条部分输出、11 条拒绝。
  前 2,050 条仅第 2,046 条改变状态，6,120 份既有产物逐字节一致。
  第 2,051–2,200 条全部完整。共 421 份定向 mjs 通过语法检查。前
  2,000 条耗时 128.38 秒、峰值 RSS 261,521,408 字节，随后 500 条
  为 38.50 秒和 201,523,200 字节。
- 定向 CTest 11/11，固定实编译套件 49/49。替换平台导入后，真实的
  `createChannelParams` 通过参数映射、异常身份和原接收者冒烟检查。
  证据位于 `build/review/b2h-event-channel/` 的 `ownership-big.log`、
  `ownership-red.log`、`ownership-differential.log`、`caught-o0-trace.log`、
  `repro-final.jsonl`、`final-2500-comparison.json`、`record-smoke.log`、
  `merged-ctest.log` 和 `final-compiled-sources.log`。
- 按顺序下一条拒绝是第 2,202 条 `CMManager`（5132818）。创建方法
  5133164 在 PC 44 写入类自身词法单元，PC 59 调用初始化器 5133483，
  初始化器在 PC 8–18 读取、检查并构造该值。尝试建立类自身绑定时，
  `PrepareClassTree` 的成员准备阶段在 `AsyncCompletionFailure` 内报告
  `AwaitRegionError::kUnsupportedShape`，类自身路径的上层回执将其归入 `kScope`。
  32 个实编译变体中，24 个基础自身绑定、实例字段、导入和异步方法变体
  已完整。私有字段和嵌套独立类的变体分别保留不同叶因。证据位于
  `build/review/cm-manager/` 的 `creator.txt`、`initializer.txt`、
  `trace-leaf-big.log` 和 `repro-before.jsonl`。

## await 拒绝路径的跳转与共享（2026-11-23）

1. **根因是否共用。** 第 2,202 条 `CMManager`（5132818）的
   `resetData`（5133251）在 PC 305 等待，PC 327 把普通恢复送到 PC
   402，拒绝经 PC 329 到 PC 398 的结果读取和 PC 400 的重新抛出。
   原有远跳归一化只为相邻拒绝后的普通续接生成跳转，因此成员准备拒绝，
   类自身绑定的调用方只收到 `kScope`。两种布局共用的义务是保持普通恢复、
   原拒绝值和异常派发的对应。
2. **哪里还会触发。** 同一编译器重排可发生在分支、switch、循环、闭包及
   try/catch/finally 中。合成方法覆盖独立拒绝、多处等待共享拒绝、反向
   跳转、普通边同时进入共享尾部，以及用户 catch 覆盖两端。200/201 和
   400/800 查验共享路径长度及等待点规模。36 个 API 12/18、O0/O2 实编译
   方法对照覆盖上述控制结构和类静态成员，共 576 次 Node 行为检查。SDK
   对照抽取的 44 个等待点均使用相邻拒绝，新增布局由原始样本和合成字节码
   直接覆盖。
3. **哪些前提下可直接复用。** 仅透明跳转、同一个恢复结果和相同的选定
   异常派发允许复制。测试保持普通目标和拒绝 throw 的原始 PC，验证用户
   catch 映射和共享原尾部。错误拒绝值、跳转环、不同 catch、普通路径
   读取已移除比较结果均拒绝。在原始记录恢复的 `resetData` 上，用宿主
   桩验证类自身初始化、成功、原对象拒绝、同步抛错、无变化及空用户。
4. **是否由同一机制覆盖。** `FindAwaitBranchLayout` 为两种布局提供边
   编辑，`Rebuild` 实现对应归一化，现有 `FindAwaitRegions` 及 catch
   证明验证保留的分派、活跃性和域边界。并发异步函数经过同一异步归一化。
   定向拒绝终点缓存和入口失效处理不随等待点重复扫描共享路径，新增索引为
   O(I) 空间，偏移查找使工作上限为 O((I+H) log(I+H+1))。生成器原始
   协议的覆盖边界见 `shape-restrictions-audit.md`。

- 定向 CTest 32/32，固定实编译套件 49/49。前 2,500 条中 2,480 条完整、
  9 条仅结构、1 条部分、10 条拒绝。仅第 2,202 条改变状态，7,440 份既有
  源码和位置产物逐字节一致，421 个定向 mjs 语法检查通过。
- 前 2,000 条耗时 126.68 秒，峰值 RSS 262,488,064 字节。随后 500 条
  耗时 35.83 秒，峰值 RSS 200,474,624 字节。所有数字来自这两段的重新
  验证。证据在 `build/review/cm-manager/` 的 `final-2500-comparison.json`、
  `final-ctest.log`、`compiled-sources.log`、`layout-source-smoke.log` 和
  `record-smoke.log`。SDK 布局见 `sdk-await-layout.json`。
- 按顺序的下一条拒绝是第 2,204 条 `CMDistCloud`（5134006）。方法
  5134437 在 PC 9997 用 v1 拒绝，而 PC 2 把异步状态存到 v0。现有
  `NormalizePromiseRegisters` 的传递复制候选在达到 63 个寄存器时提前
  返回。静态复制图共有 65 个可达寄存器，尚未判断哪些会沿实际控制路径
  持有 Promise。上层报
  `AsyncCompletionCheck::kPromiseIdentity`（PC 9993）。证据在
  `build/review/cm-dist-cloud/method.jsonl`、`trace-promise.log`。

## CMDistCloud 的异步状态身份（2026-11-23）

1. **根因是否共用。** 第 2,204 条 `CMDistCloud`（5134006）的方法
   5134437，静态复制闭包包含 65 个物理寄存器，旧分析到 63 个时在读取
   任何路径事实前提前退出。上层在 PC 9993 报 `kPromiseIdentity`。
   寄存器复用和复制链增长都需要按实际定义解析身份。将旧掩码临时扩到
   128 位只能用于定位下一失败阶段。
2. **哪里还会触发。** 临时值复用、分支合流和循环回边、catch 入口及
   await 恢复都可经过同一类复制。24 个动态 12.0.6/24.0 构造变体覆盖
   60/62/200/201/400/800 个新增复制槽、临时槽复用和挂起恢复。
   旧引擎拒绝 20 个变体，当前引擎全部完整，252 次 Node 返回、抛错及
   thenable 对照通过。既有动态版本样例及固定实编译套件亦通过。
3. **哪些前提下可直接复用。** 进入指令成功产生状态，受保护区和恢复边
   同属该方法。按原 VM 异常派发，异常路径仅重新定义累加器。验证低位和
   宽寄存器编码、通过 `lda/sta` 及寄存器间复制的合流、循环回边，以及
   普通值占据旧槽时的保留。一个前驱提供普通值、复制之前发生异常的合流
   反例拒绝。原有的状态向外逃逸及调用窗口验证继续适用。
4. **是否由同一机制覆盖。** `RawEventGraph` 与 `RegisterSsa` 提供
   分阶段边及到达定义，单个身份通过同一份 copy/phi 图传播到所有读取。
   两种来源标记至多各传播一次，额外存储与定义和依赖边线性相关。
   `NormalizePromiseRegisters` 直接消费该证明发布改写并保留来源。
   await THROW 常量仍有独立的单字跟踪器，尚待按常量定义复用此类证明。

## CMDistCloud 的迭代器关闭复制归属（2026-11-23）

1. **根因是否共用。** 恢复异步状态后，方法 5134437 的 PC 200、操作 50
   暴露 `kTemporaryReason`。初始规划只计入真正的调用实参读取，作为
   `kAlias` 的关闭复制已排除。后续的 `kForOfEvent` 归属覆盖放置标签
   后，重放多计入 12 个纯复制的读取。第 1,950 条恢复时已经统一处理
   私有复制，本次涉及已证明关闭端口内的复制和普通结果。
2. **哪里还会触发。** 多个完成出口、嵌套或相邻循环及 catch 活跃结果
   可以共享同一生产者。实编译迭代器出口行为对照 2,592 组，关闭后活跃
   值对照 624 组，原生快照对照 952 组。构造求值输入直接验证关闭复制
   和真正实参共同引用一个生产者时的读取数。
3. **哪些前提下可直接复用。** 复制必须可纯擦除且已归迭代协议，普通
   需求由完成端口、真实用点及保留 phi 输入承担。反例覆盖带异常效果的
   复制、无协议归属及无完成端口。迭代、关闭、异常身份和普通值快照仍由
   原有行为测试核对。
4. **是否由同一机制覆盖。** 规划和校验共用 `IsForOfProjectedUse`
   消费协议证书，解决标签更新带来的计数差异。每次读取增加常数工作，
   无额外 CFG 遍历。该方法通过求值校验后到达 `EmbedSelectionStages`。
   操作 818 和 840 拥有独立异常暂存范围，都映射到表达式 127，第二次
   嵌入触发 `FunctionTreeError::kOwnership`。按记录顺序继续处理这个
   表达式位置证明。

- 定向 CTest 43/43，固定实编译 49/49。前 2,500 条仍为 2,480 条完整、
  9 条仅结构、1 条部分和 10 条拒绝。仅第 2,204 条的首个失败阶段变化。
  7,443 份既有产物逐字节一致，421 份定向 mjs 通过语法检查。
- 前 2,000 条耗时 128.17 秒、峰值 RSS 265,158,656 字节；随后 500 条
  耗时 37.33 秒、峰值 RSS 218,382,336 字节。5134437 的方法采样在树
  放置拒绝前用时 184.48 毫秒。验证产物在 `build/review/cm-dist-cloud/`，
  包括 `wide-baseline.log`、`trace-uses.log`、`trace-placement.log`、
  `final-2500-comparison.json`、`final-ctest.log` 和 `method-performance.log`。

## CMDistCloud 的异常暂存与表达式归属（2026-11-23）

1. **根因是否共用。** 方法 5134437 的惰性模块读取和 TDZ 检查在工作操作
   818 和 840 分别保留异常边 1691 和 1736，最终共用一个模块读取表达式。
   原生迭代器关闭已接管这两条边上的暂存。表达式森林仍发布两组零长度的
   赋值范围，树构建把它们都登记为同一表达式的嵌入前缀。触发条件是已证明的
   异常边覆盖被误当作需要源语法的暂存写入，适用于共享表达式位置的多种指令组合。
2. **哪里还会触发。** 普通局部暂存、共享组、原生关闭、结果提交点保存
   组合后，都可能保留异常边证据且没有需要在抛错点插入的写入。
   `exception_copies_test` 和 `exception_result_stages_test` 分别覆盖单点和分组暂存
   经结果保存投影，同时检查仍需写入的异常暂存。API 12/18、O0/O2 的 88 个实编译对照
   包括 eager/lazy 导入、短路、条件选择、await 前后、闭包、switch、
   finally、多出口和连续读取。52 个完整变体源码逐字节一致，6,288 次 Node
   检查核对求值顺序、迭代器关闭和异常身份，导入在对照中使用访问器桩。
   另 36 个变体的首个拒绝证据一致。原始记录直接复现同一表达式的双空前缀。
3. **哪些前提下可直接复用。** 只发布实际需要写入的暂存范围。缺少写入的
   情况仍由原生关闭或结果保存的证明承担，非空范围仍检查原边、赋值和求值
   顺序。篡改结果保存目标、交换保存值或缺失结果保存证明均被拒绝。两条
   非空范围试图占同一表达式位置时仍要求解决其具体顺序和归属。
4. **是否由同一机制覆盖。** 表达式森林为每个非空范围发布已证明的根操作
   和入口。树按该范围嵌入，独立 TreeFlow 依据异常、结果和迭代器计划复核
   写入及覆盖。入口和根的对应不再由树从原始组计数重新推导。相关遍历随
   暂存范围和赋值数线性增长。

- 重建 `abc_structure`、`abc_semantic` 和定向单测。两项异常复制和结果暂存
  CTest 通过，固定实编译套件 49/49。`phased_decision_prefix_test` 的
  `retained_prefixes` 断言在本实现与同测试链接 39cec14b 的异常复制、树构建
  和边验证实现时均失败。新增的两项空范围断言在 39cec14b 实现失败，在本次实现通过。
- 前 2,500 条为 2,480 条完整、9 条仅结构、1 条部分和 10 条拒绝。仅第
  2,204 条的首个失败位置变化。7,443 份既有产物逐字节一致，421 份定向 mjs
  通过语法检查。前 2,000 条用时 128.95 秒，峰值 RSS 250,363,904 字节。
  随后 500 条用时 40.44 秒，峰值 RSS 216,612,864 字节。
- 同记录的下一处失败是方法 5134437 的原始 PC 7036，普通条件分支边 4083
  有八个 `kIdentity` 复制和一个保留复制 `ValueId{127} → ValueId{152}`。
  该保留复制的赋值未挂入树，放置仍为 `kOriginal`。两端的操作 2000 和
  2256 都属于关闭内部区域，映射到同一个 `kForOfEvent` 语句。下一步核对目标
  phi 的下游需求与完成端口的归属。证据见 `build/review/cm-dist-cloud-stages/`
  的 `trace-placement.log`、`trace-orphan-phi.log`、`recheck-baseline.log`、`confirmed-ctest.log`、
  `final-compiled-sources.log`、`probe-behavior.log` 和 `final-2500-comparison.json`。

## CMDistCloud 关闭合流的循环内绑定复用（2026-11-23）

1. **根因是否共用。** 方法 5134437 的原始 PC 7036 保留复制进入关闭内部
   合流 152，经关闭出口进入普通合流 166，最后在 PC 8348 被条件判断读取。
   合流 152、139、Catch 合流 230 和纯复制都传递外部普通合流 127。
   之前的 `IndexNativePhiAliases` 只接受函数调用中至多执行一次的合流根。
   第 1,643 条曾为隐式关闭与 Catch 接入同一证明，本次补上每次循环激活
   可复用同一绑定的情况。
2. **哪里还会触发。** 自然循环、异常重入、多个关闭入边以及内部 Catch 后
   再合流都需证明每条边携带当前激活的值。SDK API 12/18、O0/O2 的 28 个
   变体覆盖 `break`、`return`、条件、`finally`、闭包、`switch` 和多处
   退出。四个 O2 变体由拒绝变为完整，16 个完整变体通过 5,760 次 Node
   对照，包括 1,440 次新恢复行为。两个此前完整的 `return` 变体减少了
   冗余异常暂存，行为与原始源码一致。另 12 个变体仍在各自既有阶段拒绝。
3. **哪些前提下可直接复用。** 传输链的每个合流或纯复制定义须由普通合流根
   严格支配，且每个输入携带同一根的当前激活。原始 SSA 可用性证明定义支配
   其所有用点，包括合流的入边。若根再次执行，任何到下游用点的路径都须
   重新经过对应的传输定义。绕过定义、缺少输入、根只有协议存储的对照保留
   独立绑定。200、201、400、800 节点的连续传输链验证工作量比例。
4. **是否由同一机制覆盖。** `IndexNativePhiAliases` 继续发布共用的绑定映射，
   先消费既有身份、支配与 CFG 循环证明，再对可重复执行的根按用点传播拒绝。
   全部值和用点只索引一次，每个失败值至多入队一次。并行复制用锚点的实际
   读位置排程，以保留同一条边上覆盖写入之前的旧值。原始合流输入和异常
   归属仍由独立验证核对，只有执行计划采用映射。

- 重建 `abc_structure`、`abc_semantic`。异常复制、结果暂存、phi 复制三项
  定向 CTest 通过，新的循环传输链断言在链接 `aad16484` 的别名分析时失败。
  固定实编译套件 49/49。方法 5134437 的树草稿通过构建及语义校验，包含
  159 条树语句和 2,856 个原操作归属。
- 前 2,500 条为 2,480 条完整、9 条仅结构、1 条部分和 10 条拒绝。仅第
  2,204 条的首个失败位置变化，7,443 份既有产物逐字节一致，421 份 mjs
  通过语法检查。两段耗时分别为 129.07 秒和 40.97 秒，峰值 RSS 分别为
  261,292,032 和 233,357,312 字节。
- 同一记录接下来报告另一异步方法 `requestRpc`（5134321）在求值阶段的
  `kResourceLimit`。读取阶段成功准备了相位体，下一步定位求值哪个分配或
  保留状态触发限额。验证产物在 `build/review/cm-dist-cloud-phi/`，包括
  `trace-dominance.log`、`trace-verified-draft.log`、`sdk-probes.jsonl`、
  `sdk-behavior.log`、`direct-ctest.log`、`baseline-test.log`、
  `final-compiled-sources.log`、`final-2500-comparison.json`、`method-memory.log`
  和 `memory-performance.log`。

## CMDistCloud 的嵌套选择内存占用（2026-11-23）

1. **根因是否共用。** `requestRpc` 的求值在 `VerifyPhaseSelectionOperands`
   重放嵌套选择时，`NestedPhaseSelections` 为全部 6,019 个相位块预留
   `SelectionRegion`。求值验证收到 15,774,589 字节，选择校验入口为
   3,652,158 字节，预留处剩余 86,362 字节，发生 2,985,424 字节请求失败。
   内存需求被整个 CFG 的块数放大。已有平面选择分析按可产生候选的分支预算。
2. **哪里还会触发。** 大方法中的 `Before`、`Commit`、透明复制、异常、关闭
   和挂起路径都能增加相位块数量。直接回归在保持没有选择候选的前提下，把
   透明路径扩至 200、201、400、800 个块。实编译嵌套引用和保留选择用例继续
   验证有真实嵌套候选时的求值顺序、接收者和异常结果。
3. **哪些前提下可直接复用。** 候选使用索引引用，容量增长后仍对应原来的区域。
   扩容同时计入新旧两份缓冲，释放旧缓冲后归还其占用，峰值仍受同一预算
   控制。只有实际进入候选集合的区域需要分配槽。关闭、异常和普通控制边的
   验证仍由原证明承担。`phase_composition_test` 的约束在 `aad16484` 上
   触发资源异常，本次通过。
4. **是否由同一机制覆盖。** 发现和校验共用 `NestedPhaseSelections` 的候选
   存储，区域引用、候选和拒绝条件沿用原机制。区域数组按发现数几何增长，
   容量与实际候选数成比例。按块或边索引的轻量路径表仍用线性空间。

- `CMDistCloud` 第 2,204 条完整，生成 `CMDistCloud.ets` 和两类位置表。
  `requestRpc` 相位表达式校验通过，方法采样求值约 72 毫秒，建树约 218 毫秒。
  Node 使用宿主桩替换导入，检查 `updateTimeCDN` 的嵌套匹配、耗尽、循环体
  及关闭异常，以及 `requestRpc` 的空入参、登录拒绝、空结果、原对象拒绝。
  这八条运行路径和适配后源码语法检查通过。
- 定向 CTest 7/9，另两项 `for_of_selection` 测试在本次及链接
  `aad16484` 的基线均在转发变异断言 `for_of_iteration_test.cc:205` 失败。
  固定实编译套件 49/49。前 2,500 条为 2,481 条完整、9 条仅结构、1 条
  部分和 9 条拒绝。仅第 2,204 条改变状态。7,443 份既有产物逐字节一致，
  421 份定向 mjs 通过语法检查。前 2,000 条耗时 129.90 秒，峰值 RSS
  247,398,400 字节。随后 500 条耗时 43.17 秒，峰值 RSS 222,838,784 字节。
- 下一条第 2,206 条 `CMCardService`（5136724）的异步方法 5137219
  在 PC 594 的 `CALLTHIS1` 报 `CallReferenceError`。原始 PC 484 读取成员
  后保存到 v13，随后另一个对象的属性读取经过 null/undefined 分支产生参数
  v8，PC 594 用 v12 作接收者。这条路径需继续证明已读取成员与惰性参数的
  顺序和异常归属。字节码见 `build/review/cm-card-service-next/method-named.txt`。
- 内存定位记录在 `build/review/cm-dist-cloud-phi/` 下的 `eval-budget-2.log`、
  `eval-verify.log` 和 `phase-budget-2.log`。最终产物和证据在
  `build/review/cm-dist-cloud-sparse/` 下的 `final-record/`、`record-smoke.log`、
  `baseline-test.log`、`direct-ctest.log`、`final-compiled-sources.log` 服务于
  状态复核，逐字节比较见 `final-2500-comparison.json`。

## CMCardService 的合流读取与关闭完成值（2026-11-23）

1. **根因是否共用。** 异步方法 `queryTemplate`（5137219）的成员调用在
   PC 594 拒绝。选择分支内的 PC 572 只给依赖同一绑定的异常合流复制寄存器。
   `PhiCopies` 已证明两者同一，活跃性仍把原始复制当作源码读取，导致惰性
   参数无法组成选择表达式。PC 1395 随后暴露了同一交接问题，PC 948 的
   寄存器复制仅供已投影的迭代器关闭使用。记录对照还揭示一处反向遗漏，
   第 1,044 条 `MarsDataJson` 和第 1,670 条 `DeviceConfigUtils` 的完成
   语句从关闭证明取出值，旧版关闭路径没有将该读取交给活跃性。首次失败
   均在表达式树读取该值，取值位置由 `regressions/trace-caller.log` 确认。
2. **哪里还会触发。** 同样的交接发生在成员、计算属性和可选调用的参数跨
   `try`、`await` 或迭代器关闭时，也发生在纯值跨普通合流、异常快照和
   `return`、`throw` 完成边时。API 12/18、O0/O2 的 384 个独立编译变体
   组合上述条件，在基线及本次均完整，输出逐字节一致，27,648 次 Node 对照
   核对惰性分支、接收者、参数顺序、迭代器关闭和抛出结果。真实记录和
   `IdentityReadLiveness` 分别验证此次拒绝及其最小化证据。
3. **哪些前提下可直接复用。** 等值合流读取经验证的同一根。输入值可能变化
   时仍读取真实输入。协议所属的异常复制只有在异常计划覆盖该投影时才能省略。
   源码会执行的关闭完成语句继续读取实际值，即使原始用点属于私有传输。
   定向测试检查保留值、协议异常未获覆盖、伪造绑定、缺失完成值等反例。
   实编译关闭载荷的 O0 和默认优化两份产物均完整。`CMCardService` 适配
   宿主导入后通过七条 Node 路径，覆盖参数求值期间替换成员后仍调用先前
   读取的函数、接收者以及关闭异常与原异常的优先关系。
4. **是否由同一机制覆盖。** phi 构建与校验共享 `PhiIdentityRoots` 规则，
   由复制计划发布已保留的根。`PhiInputDemand` 将该根及现有协议归属交给
   活跃性构建和验证。关闭分析把原有端口和显式完成路径的载荷发布为同一份
   `ForOfNativeOutput`，活跃性、读取计数和关闭表达式采用相同的完成条件。
   操作归属保持贯穿读取计数和建树。值与用点索引、关闭边检查均按图规模线性执行。

- 定向 CTest 13/13，固定实编译测试 49/49。前 2,500 条为 2,482 条完整、
  9 条仅结构、1 条部分、8 条拒绝。仅第 2,206 条改变状态。7,446 份既有
  产物中 7,425 份逐字节一致，20 份完整源码仅重编号局部绑定，按词法作用域
  核对定义与引用均一一对应。另一份为部分恢复的 `AlogUtil.mjs`，其
  `modifyModelMap` 简化可选调用并通过 192 次行为对照。421 份 mjs 通过
  语法检查。两段耗时 132.01、44.76 秒，峰值 RSS 264,077,312、222,494,720
  字节。
- 产物位于 `build/review/cm-card-service/verified/`，包括 `record/`、
  `record-smoke.log`、`direct-ctest-final.log`、`compiled-sources.log`、
  `behavior-probes.log`、`final-2500-comparison.json`、`alpha-check.log`
  和 `compare-alog.log`。下一条是第 2,308 条 `CashierWebPage`（5209018）。
  方法 5210855 的底层拒绝已定位到 `ProveExceptionLocals` 在工作 PC 285
  报出的 `ExceptionLocalError::kUninitialized`，见
  `build/review/cashier-web-next/trace-values-pc.log`。

## CashierWebPage 的词法环境快照值域（2026-11-23）

1. **根因是否共用。** 方法 5210855 的 PC 285 从旧环境取得 slot 0，PC 289
   退出，PC 290 成功分配新环境后，PC 294 恢复该快照。已有证书将此 slot
   归类为每轮重新初始化，初始化语句位于 PC 250。PC 217 直接进入 PC 285
   的分支绕开 PC 250，因此快照可能携带 Hole。原始词法分析把快照当成需要
   当前源码绑定的普通读取，错误地要求 PC 250 支配 PC 285。证书及阶段
   对照见 `build/review/cashier-web-next/trace-renewal.log`。
2. **哪里还会触发。** API 12/18、O0/O2 的 64 个独立编译变体涵盖循环中
   的 `continue`、标签退出、条件块、提前捕获、普通初始化及 `try/catch`。
   `continue`、标签退出和条件块的 24 个变体复现了同一个相位准备拒绝，
   本次均进到 `CellEvaluationError::kInitialization`。20 个原本完整的
   变体的源码和双位置表逐字节一致，8 个提前创建闭包且可能读到旧值的
   变体保留原拒绝。证据在 `build/review/cashier-web-next/sdk/`。
3. **哪些前提下可直接复用。** 仅当已经重放环境更新证明、成功配对快照与
   恢复，且对应 slot 的每个实际观察都由当轮初始化保障，才允许把缺少
   支配写入的快照导入为 `Language | Hole`。锁定运行时的
   `ObjectFactory::NewLexicalEnv` 用 Hole 初始化新槽位。恢复的 Commit
   不增加普通初始化覆盖，也不参与延迟声明的初始化写入选择。普通读取和
   需保留的跨轮绑定继续使用原约束。单测验证
   分支跳过写入、篡改读取归属及语言值输入域反例。新断言在旧实现复现
   `kUninitialized`，修复后在 Hole 传输入域通过，在语言值输入域拒绝。
4. **是否由同一机制覆盖。** `EnvironmentRenewal` 在已有按绑定分类的证书中
   发布 `kResetSnapshot` 和 `kResetRestore`，由词法分析和相位值域分析使用。
   按槽位查找在现有有序表执行，每笔传输至多一次二分查询。原始相位和
   异常边保留。实际方法在源码单元初始化报告 `CellInitializationError::kDomain`
   后仍拒绝。该阶段需消费同一证书，验证快照和恢复的传输闭合，包括穿过
   复制及合流的用途，并消除超出源码绑定作用域的私有传输。

- 定向 CTest 5/5，固定编译与行为测试 50/50。100、200、201、400、800
  个编译槽位的规模校验通过。前 2,500 条仍为 2,482 条完整、9 条仅结构、
  1 条部分恢复、8 条拒绝。第 2,308、2,309 条的首个拒绝阶段推进，状态一致。
  7,449 份既有产物逐字节一致，421 份 mjs 语法校验通过。两段分别耗时
  125.55、38.54 秒，峰值 RSS 为 268,681,216、219,267,072 字节。
  验证产物在 `build/review/cashier-web-next/final/`，
  含 `ctest.log`、`fixed-sources.log`、`scale.log`、记录回执和批次对照。
  `native/trace-init.log` 保留底层值域定位。

## Cashier 页面跨轮复位传输的源码投影（2026-11-23）

1. **根因是否共用。** `CashierWebPage.onBackPressPage`（5210855）与
   `CashierWebSubWindowPage.onBackPressPage`（5213165）的闭包按按钮创建，
   空按钮和空标题路径直接越过当轮声明。准备阶段保留了原快照的
   `Language | Hole`，求值阶段仍把复位协议当作必须生成语言值的词法读取。
   初次接入后，两个页面及 24 个样例均越过初始化校验，暴露出家族写入
   验证将已投影的恢复写入计入源码保留写入。最终分别核对每条原始写入的
   证明和每条仍存在的工作写入。
2. **哪里还会触发。** API 12/18、O0/O2 的 `continue`、标签退出、条件块
   及 `try/catch` 组合中的 24 个变体全恢复。44 份完整结果通过 8,448 条
   Node 对照，检查同步、跨轮和延迟回调，被筛除项的读取次数，以及原异常
   对象。20 个原本完整的变体的 60 份源码与两类位置表逐字节一致。8 个
   可能观察旧值的提前捕获反例保持原拒绝。两个真实页面各通过六个宿主桩
   场景，覆盖倒序和重复触发回调、过期值读取、跳过无标题按钮，以及读取或
   `ArrayList.add` 抛出时保留异常身份。两个页面分别验证了生命周期事件的
   接收者和关闭子窗口的接收者。
3. **哪些前提下可直接复用。** 原环境证明需配对同一槽位的快照和恢复，且每个
   实际绑定观察都由当前轮的初始化保障。复位读取与写入的固定词法效果和
   不抛出性质由原始语义核对。快照的全部 SSA 用途需要闭合在确认的恢复、
   纯复制和合流中。合流包含其他输入也要继续追踪。单测分别验证无观察的
   混合合流、用它作为分支条件的反例，以及篡改投影来源的拒绝。
4. **是否由同一机制覆盖。** `EnvironmentRenewal` 共用一份 SSA 邻接表完成
   值身份及用途闭合，发布复位槽位的操作角色和标记值。相位导入和独立校验
   使用相同证书，并保留原相位、异常边、值域及指令对应。需要投影时，
   原始操作和输入仍有类型化省略来源。词法源作用域和家族写入验证只为真实
   工作读写建立访问，同时从同一原始证书逐条核对省略的恢复。传输闭合逐
   用点访问，前置槽匹配使用有序索引。100、200、201、400、800 个槽位
   规模测试通过，800 槽位计费工作量 3,153,216。

- 定向 CTest 7/7、固定编译与行为测试 50/50。补齐了 `internal_value_test`
  中聚合字段初始化，使原有诊断用例可重新编译。前 2,500 条复扫为 2,484
  条完整、9 条仅结构、1 条部分恢复、6 条拒绝。仅第 2,308、2,309 条变化。
  7,449 份既有产物逐字节一致，421 份 mjs 语法校验通过。两段分别耗时
  128.27、41.14 秒，峰值 RSS 254,590,976、216,875,008 字节。
- 证据位于 `build/review/cashier-web-projection/`，包含 `second-record/`、
  `next-record/`、`second-probes.log`、`record-smoke.log`、`final-tests.log`、
  `compiled-sources.log`、`scale.log` 和 `final-2500-comparison.json`。
- 第 2,325 条 `CashierLog`（5224826）的方法 5225151 在数组构造序列拒绝。
  外层数组 PC 30 的前三次写入完成到 PC 79，随后 PC 91 分配内层数组，
  内层在 PC 99 写入一项并在 PC 113 展开剩余参数，PC 124 的 `apply`
  消费该数组，随后 PC 128 将调用结果写入外层的索引 3。
  当前结构顺序查询把所有数组的锚点排在一个序列中，外层的直接后继遇到
  内层分配。因此需要证明嵌套构造的所有权和求值顺序，包括含 getter、
  异常与可观察别名的反例。见 `build/review/cashier-log-next/trace-owner.log`。

## CashierLog 嵌套展开数组的构造归属（2026-11-23）

1. **根因是否共用。** 第 2,325 条 `CashierLog`（5224826）的方法
   5225151 首先在数组存储步骤发现失败。旧结构顺序把内层分配当作外层
   写入的全局直接后继。O0/O2 的直接嵌套、三个层级、兄弟数组与嵌套
   展开调用均在同一义务拒绝，先完成子数组再分配父数组的旧例仍完整。
   之前分离结构锚点和效果证明允许跳过普通右值事件，其他数组的构造也是
   结构锚点，因此未覆盖这类组合。新的结构顺序按分配身份分组，每条步骤
   仍由同组上一条步骤的成功完成支配。
2. **哪里还会触发。** 两档优化下恢复内层作为元素或展开操作数、在外层
   展开前后插入内层、展开调用、同一捕获区及 `for…of` 循环内构造。18 个
   完整变体通过 810 条 Node 对照，检查 getter、迭代器、调用接收者、异常
   对象与短路。子数组另有观察的两个反例触发唯一用途拒绝。真实记录通过
   36 条宿主桩检查，覆盖六个级别的调用、`fatal` 的独立数组参数、各级
   getter 和格式转换异常。宿主桩替换 ArkTS 导入并直接运行恢复函数。
3. **哪些前提下可直接复用。** 子构造必须有唯一的源码消费者，且整个分配、
   右值、更新与展开过程在消费前必达，按原效果和异常顺序访问。保留了对
   未拥有的回调、互换兄弟副作用、旁路与其他读取的拒绝。原生证书测试
   验证两层至 800 层、单块与逐操作拆块及额外观察。拆块 200、201、400、
   800 层的计费工作分别为 117298、117843、235206、472056，全程共享
   支配与效果索引。
4. **是否由同一机制覆盖。** 数组构造计划持有每个分配的有序步骤和唯一
   右值消费者。完整效果验证从根遍历组合构造，一次核对每个事件的正常
   前后继及 catch 状态。树构建复用已有的依赖调度，按同一计划生成子表达式。
   已发现三类未覆盖的组合。`[h.first,[h.second,h.third],...b]` 与
   `[h.first,{x:[h.second,...a]},...b]` 缺少普通数组或对象的定义用途
   归属。`{x:[h.first,[h.second,...a],...b]}` 缺少将已证明的完整数组
   验证结果作为对象右值复用的通路。`[h.first,h.flag?[h.second,...a]:[h.third,...b],...a]`
   需要把条件选择的路径证明接入数组元素。对应 O0/O2 复现与拒绝位于
   `build/review/cashier-log-next/composition/`。

- 固定编译与行为测试 50/50。定向 CTest 6/7。`literal_plan_test` 在
  第 1139 行的普通流 suspension 反例失败，用 `9ddd2f68` 的两个原实现
  对象重新链接后在同一行失败。数组构造及规模测试通过。
- 前 2,500 条复扫为 2,485 条完整、9 条仅结构、1 条部分恢复、5 条拒绝。
  仅第 2,325 条状态变化，7,455 份既有源码与位置产物逐字节一致，421
  份 mjs 语法检查通过。两段分别耗时 123.02、33.81 秒，峰值 RSS
  258,916,352、216,449,024 字节。证据位于
  `build/review/cashier-log-next/`，包含 `final-2500-comparison.json`、
  `nested-scale.log`、`compiled-sources.log`、`literal-plan-baseline.log`、
  `record-behavior.log` 及 `sdk/behavior.log`。
- 下一条拒绝为第 2,348 条 `CdpUepTraceEventManager`（5236044）。方法
  5237332 的 PC 705 在调用引用验证失败，诊断记录含属性与调用位点。

## CdpUepTraceEventManager 的嵌套调用参数（2026-11-23）

1. **根因是否共用。** 第 2,348 条 `reportTraceProcess`（5237332）的 PC 705
   在最后一个已选择参数的汇合后验证后续参数。外层方法已在 PC 542 读出，
   PC 576 的捕获读取位于后续加法左侧，右侧是 PC 694 的内层方法调用。
   旧组合将内层已有的 callee 证明留在独立域，并在物理寄存器复制处消费
   内层选择。部分复制位于其他参数的汇合之后，导致后序组合无法到达该
   参数原有的汇合。前一次 `checked_call_suffix` 修复处理同一调用的有限
   后缀，已有内层调用证明和参数传输未被组合消费。独立实编译的直接、
   加法包裹和兄弟调用复现同一个后续参数门禁。见 `trace.log` 与
   `details-record.log`。
2. **哪里还会触发。** 两档优化下验证内层作为直接参数、加法左右操作数、
   一个参数内的兄弟调用及内层含早于选择的参数。先完成参数再读取外层
   方法的样例仍具原始顺序。API 12、18 的 O0/O2 固定样例各有 62 项行为
   对照，涵盖捕获值变更、覆盖已读方法、原接收者和异常身份。原来的
   `checked_call_suffix` 和 `phased_nested_call_prefix` 一同通过。
3. **哪些前提下可直接复用。** 内层方法的引用和选择消费必须已有正确归属。
   复制按实际参数用途回到同一选择的汇合，复用原有的捕获状态、无额外
   边复制与必达顺序检查。固定反例在内层 getter 中改写捕获槽，验证加法
   仍必须在调用之前取出旧对象、在调用之后做转换。交换加法的两个输入
   会被行为验证检出。真实记录的 92 项宿主桩检查执行 `reportTraceProcess`，
   检查 `AdLogUtil.debug` 和 `util.format` 的接收者与读序、三个原始合流
   参数、catch 和后续事件对象字段。
4. **是否由同一机制覆盖。** 外层 `Composition` 在已证明的同一个 `UseId`
   复用内层引用，引用的前缀、分支和异常继续由已提交的选择证明负责。
   另以原 phi 汇合作为相应用途的完成边界。候选计划先走既有组合与收口，
   仍有未闭合调用且含已提交内层引用时，才使用同一组合器扩展一次。
   只记录采用该证明域的执行根，验证按根选择同一个证明域。初稿全局扩大
   重放导致 `MarsDataJson` 出现拒绝，保留旧根的重放方式后已逐字节恢复。
   `[triple-O0, triple-O2]` 仍缺将尚未提交的中层调用和父调用一起证明的
   依赖关系。`tdz-O0`、`tdz-O2` 的真正可能抛出检查仍未和这种嵌套
   后缀联合收口。复现和比较在 `build/review/cdp-uep-next/`。

- 固定编译与行为 51/51，定向 CTest 7/7。独立规模样例 20、100、200、201
  个兄弟调用完整，CLI 墙钟时间分别为 28、132、363、371 毫秒。400 个调用
  在基线和当前均报告类型化内存上限，当前 CLI 为 1,118 毫秒。
- 前 2,500 条复扫为 2,486 条完整、9 条仅结构、1 条部分恢复、4 条拒绝。
  仅第 2,348 条状态变化。7,458 份既有产物对照中 7,457 份逐字节一致，
  421 份 mjs 通过语法检查。第 2,006 条 `NativeComponent/index.mjs`
  的可选调用前缀从 `($value4 = this.widgetCreators)?.keys()` 变为
  `($value4 = this.widgetCreators, $value4?.keys())`，位置表逐字节一致。
  32 条真实恢复方法的宿主对照确认同一读取次数、接收者、迭代和异常身份。
  两段分别耗时 119.71、33.81 秒，峰值 RSS 264,585,216、213,614,592
  字节。证据见 `build/review/cdp-uep-next/verified/final-2500-comparison.json`、
  `preserved-sources.log`、`preserved-ctest.log`、`preserved-more-ctest.log`、
  `preserved-record-behavior.log`、`widget-oracle.log` 和 `scaling-verified.log`。
- 下一条拒绝为第 2,471 条 `ChatMsgListPage`（5344807）。方法 5359298
  在树语义阶段报告类型化内存上限。

### 第 2,471 条 ChatMsgListPage 的函数族内存交接（2026-11-23）

1. **根因是否共用。** 方法 5359298 只有 89 条指令。基线首次树校验峰值
   219,417 字节，最终保留 145,362 字节。默认参数迁移后，旧对应关系与已销毁的
   校验表仍占额度，复验只剩 1,858 字节。解除后又在整族作用域校验和发布复现
   同一生命周期问题。含 808 个成员的函数族可以完成树构建，但发布仍为已销毁的
   类体准备数据保留额度。第一处发布失败位于方法 5348800 的结构校验。
2. **还会在哪里触发。** 默认参数迁移、模块别名和控制计划销毁、类成员准备与
   发布，以及入口树和子树由不同阶段计费时都经过上述交接。独立 API 18 O0/O2
   对照覆盖 40、100、200、201、400、800 个闭包，分别开启与关闭默认参数。
   基线只拒绝带默认参数的两组 800 闭包，现有实现 24/24 完整。
3. **哪些条件下可直接复用。** 旧证明或私有数组已经销毁时，由原账本归还已知
   的额度。仍存活的树按实际身份借用已持有的额度。原生用例覆盖 200、201、
   402、804 个作用域所有者，少计 1 字节仍报告资源错误，遮蔽的全局引用仍被
   拒绝。两种优化级别的固定样例各对照 4,800 项原始和恢复行为，包括闭包顺序、
   参数个数、缺省值、`null` 和转换异常身份。既有 `phased_defaults/rest` 在
   基线已可恢复，源码和位置表逐字节一致，更新为 21 项可观察行为对照。
4. **是否由同一机制覆盖。** 临时校验表由 `RecoveryScratch` 随分配释放计费，
   树的重复校验复用现有 `BorrowedPrintTrees`。类体使用 `FileFamily` 的私有
   输入清单，销毁后由持有原预算的 record、script 或函数族退回。借入的类准备
   仍由外层持有额度，局部构建器不代外层退回。新的结构、作用域、写入与发布
   校验仍独立执行，单方法的 64 MiB 及 1 秒告警、2 秒超时策略不变。

- 目标生成 601,938 字节 mjs 并通过 Node 语法检查，879 个方法的 record
  标为完整。此次未在真实 Ark 宿主执行该记录，位置产物仍为空且标记为部分覆盖。
  定向 CLI 耗时 9.12 秒，进程峰值 RSS 212,975,616 字节。
- 重新执行前 2,500 条，2,487 条完整、9 条仅结构、1 条部分恢复、3 条拒绝。
  只有第 2,471 条状态变化。7,461 份既有产物逐字节一致，422 份 mjs 通过语法
  检查。两段耗时 126.73、39.29 秒，峰值 RSS 261,472,256、243,433,472 字节。
  54 项固定编译回归和 13 项定向 CTest 通过。实测、逐文件对比及源码清单位于
  `build/review/chat-msg-next/` 的 `verified/`、`verified-sources.log`、
  `verified-native.log`、`verified-enclosure.log` 和 `scale-mixed-owner.log`。
- 顺序中下一条拒绝是第 2,473 条 `ChatMsgAnimationHelper`（5371235）。其
  初始化器方法 5371731 在原始 PC 2 的内部值检查处拒绝。

### 第 2,473 条 ChatMsgAnimationHelper 的类原型值使用（2026-11-23）

1. **根因是否共用。** 类自引用原始存储证明已验证 6 个带守卫的读取。
   首个失败点位于创建者 5371528 的安装顺序证明。PC 58 建类、PC 69 提交
   类内槽，PC 73 读取 `prototype`，PC 77 纯复制结果。旧作用域证明把仍有
   用户的复制当成外部观察，诊断停在此前检查的 PC 133 安装点。PC 97、109、
   121、133 的访问器和方法安装都是实际消费者，静态调用在 PC 145。
   同一观察义务已在成员定义投影中分别实现，类自引用证明遗漏了这一步。
2. **还会在哪里触发。** getter、getter/setter 与普通方法、抛错的初始化
   回调、静态初始化调用自身成员。四种独立源码各由 API 18 O0/O2 编译，
   8 个输入从同类拒绝变为完整。把这些类放进显式用户 `try/catch`，另 8 个
   对照仍在求值阶段拒绝，尚未抵达本项作用域证明。证据见
   `build/review/chat-animation-next/probes-baseline.log` 与 `probes-shared.log`。
3. **哪些条件下可直接复用。** 已校验的 def-use 图中，沿无效果、不可抛出且
   单一输入的活复制找到真实用途。未使用的复制没有观察。合流输入保留在原边
   上，仍由现有顺序条件处理。分阶段的原生用例用同一原型分支分别供 getter
   创建和安装，在复制链上加入提前发布时拒绝，成功安装后发布时保留原读取。
   O0 和 O2 的固定源码及往返输出各做 7 项断言，涵盖静态阶段的类身份、
   描述符及键顺序、setter 接收者和初始化异常身份。
4. **是否由同一机制覆盖。** `VisitCopyObservations` 在类自引用作用域和成员
   定义投影共用同一个迭代 def-use 遍历。每条可达使用边只访问一次，临时索引
   由现有受限分配器回收。类内存储、原型键、成员归属、静态 Commit 与异常
   可见性仍由各自证明约束。通过合流搬运一个类原型时，若当前投影无法证明该
   边上的可用性，仍是待验证场景。

- 目标 record 的 15 个方法完成，源码 5,940 字节并通过语法检查。对实际恢复
  源码使用 Node 宿主桩验证静态单例、重新创建、访问器、配置、回调异常身份
  和热替换。真实 Ark 宿主尚未验证，两份位置表仍为空。定向导出 7.63 秒，
  进程峰值 RSS 121,651,200 字节。55 项固定编译与 21 项定向 CTest 通过。
- 前 2,500 条重新执行，2,488 条完整、9 条仅结构、1 条部分恢复、2 条拒绝。
  仅第 2,473 条变更状态。7,464 份已有产物逐字节一致，423 份 mjs 通过语法
  检查。两段耗时 126.16、38.82 秒，峰值 RSS 263,536,640、248,528,896 字节。
  证据见 `build/review/chat-animation-next/verified/final-2500-comparison.json`、
  `record-smoke.log`、`shared-ctest.log`、`observation-ctest.log` 和 `compiled.log`。
- 下一条拒绝为第 2,477 条 `ChatMsgRevokeUtils`（5375177）。方法 5375582
  的原始 PC 555 是 `createemptyarray`，拒绝来自分阶段字面量存储证明。

### 第 2,477 条 ChatMsgRevokeUtils 的条件字面量归属（2026-11-23）

1. **根因是否共用。** 方法 5375582 在 PC 555 报数组存储失败，第一个缺口在
   子对象条件字段的构造证明。PC 655 分支有两条入边通向同一入口块，旧证明把
   入边数当成了入口块数。另一分支在 PC 627 和 642 执行了已配对的模块守卫，
   却未被统计为字面量求值事件。两臂局部证明通过后，短路组合又把第二个测试的
   已初始化词法读取放到了第一个测试前。证据见
   `build/review/chat-revoke-next/trace-arm.log`、`trace-after-arm.log` 和
   `trace-predicate.log`。
2. **还会在哪里触发。** 独立编译 24 个 API 18 探针，交叉验证单测试和短路
   多测试、对象和数组的三种嵌套深度、同步和异步、O0 和 O2。旧版通过 12 个
   单测试探针，修复后 24 个都恢复。固定回归叠加模块实时绑定、闭包捕获和
   `try/catch`。三路汇入的 O2 能完整恢复。三路 O0 的两个字面量臂都通过了
   局部证明，选择放置仍无法合成 PC 138、149 的中间布尔选择和 PC 172、191
   的后续决策。复现保留在 `tests/fixtures/isa/shared_literal_arms/`，追踪见
   `build/review/chat-revoke-next/trace-three.log`。
3. **哪些条件下可直接复用。** 正常前驱抵达同一个支配构造区间的入口块。
   每个构造事件及其 Commit 支配原始 phi 出口，只有该出口消费本次构造且每条
   正常路径恰好离开一次。守卫需有已验证的读配对，并保持异常出口和捕获
   状态。三个可输出的固定输入各执行 72 组 Node 对照，覆盖未选分支不求值、
   参数顺序、接收者、模块实时绑定、闭包身份及抛出的对象身份。模块依赖在
   Node 对照中均已初始化，真实 TDZ 异常路径由原始事件和异常边校验约束。
4. **是否由同一机制覆盖。** `LiteralArmIndex` 按构造入口块证明覆盖，缓存
   成功结果时为调用方保留各自的原始入边。字面量臂、选择操作数和异常校验
   使用同一个事件索引，把模块配对证明中的守卫关联到原始读取。独立谓词和
   组合谓词都消费词法初始化证明，控制流归属仍检查短路先后及 catch 状态。
   三路 O0 剩余工作在谓词组合处，需让外层决策消费已验证的中间布尔选择，
   并验证它的每次读取仍发生在允许的路径上。

- 目标 19 个方法的 record 完整，生成 12,331 字节 mjs。使用 Node 宿主桩执行
  六个场景，验证了两个标题分支、短路、模块字段、调用接收者、异常时机和
  回调捕获。真实 Ark 宿主未执行，位置表为空且方法位置只标记部分覆盖。
  定向导出 11.30 秒，进程峰值 RSS 124,305,408 字节。
- 前 2,500 条复扫得到 2,489 条完整、9 条仅结构、1 条部分恢复、1 条拒绝。
  仅第 2,477 条状态变化，7,467 份既有源码和位置产物逐字节一致，424 份 mjs
  通过语法校验。两段耗时 139.05 和 37.76 秒，进程峰值 RSS 分别为
  262,504,448 和 240,648,192 字节。53 项固定编译测试通过。16 项定向 CTest
  中 14 项通过，两项沿用基线失败，分别是 `literal_arm_view_test` 的求值计划
  断言和 `literal_field_forests_source_test` 的拒绝诊断断言。
  证据见 `build/review/chat-revoke-next/` 的 `verified/release-2500-comparison.json`、
  `record-smoke.log`、`final-compiled.log`、`final-ctest.log` 和
  `field-forest-baseline.log`。
- 按记录顺序继续第 2,480 条 `ChatMsgBasicItem`（5376753）。首次报告的拒绝位于
  方法 5378582 的原始 PC 109，短路分支已登记但没有经验证的覆盖。

### 第 2,480 条 ChatMsgBasicItem 的嵌套构造与模块守卫（2026-11-23）

1. **根因是否共用。** 方法 5378582 在 PC 109 提交外层选择，PC 149 是使用
   同一个 phi 的构造子分支。只有成员引用补救路径会登记这个子分支，普通选择
   提前返回后，校验器无法重新建立该构造域。补齐登记后，O2 还暴露了 PC 159
   的常量归属问题。纯常量与分支指令在同一块，但只有一条出边的 phi 输入使用
   它。旧值简化以“同块”为充分条件，漏掉了该边的常量重建。方法 5379800
   随后在 PC 185 报成员引用失败，追踪显示构造候选的覆盖量为 11/12。缺少的
   事件是 PC 159 的模块守卫，模块读取的配对已经独立通过。
2. **还会在哪里触发。** 12 个独立编译探针覆盖普通标量、缓冲对象、带条件
   字段的对象，以及直接返回、成员调用和 O0/O2。四个条件字段变体在基线拒绝，
   修复两处选择/常量问题后均完整。固定回归再加入实时导入和嵌套条件字段。
   只应用选择/常量修复时，模块变体在 O0 和 O2 仍于成员调用处拒绝，两者都
   依赖构造候选消费模块配对。对应追踪在 `build/review/chat-basic-next/` 的
   `trace.log`、`trace-arm-record.log`、`ref-record.log` 和
   `probe-module-ablation.log`。
3. **哪些条件下可直接复用。** 选择通过现有控制与效果校验后，才能拥有同一
   phi 的结构化子分支。分支边上的重建继续要求语言立即值、无效果、不可抛出，
   保留原始 phi 输入身份及精确值。模块守卫只有在原始读取与守卫的配对通过时才
   随读取进入构造域，其求值与异常事件仍参与校验。固定 O0/O2 各 208 组
   Node 断言覆盖惰性、接收者、callee 替换、实时绑定及抛出对象的身份。该
   对照的模块绑定已初始化，守卫的 TDZ 行为由原始边验证。
4. **是否由同一机制覆盖。** 计划发布和复验共用 `IndexOwnedSelectionBranches`，
   不依赖调用引用补救是否发生。原有 `RematerializePhiLiterals` 在单后继
   源块保留已有选择，在分支源块把对应常量下沉到原始 phi 边的拆分块。
   普通选择和联合成员引用的构造依赖直接消费求值阶段已有的模块配对索引，
   独立的原始事件和最终表达式验证仍检查各自义务。

- 目标 record 的 226 个方法完整，生成 65,999 字节 mjs。Node 宿主桩从实际
  `initialRender` 执行两处恢复的构造回调，共验证七个分支场景。真实 Ark
  宿主未执行，两份位置表为空。定向导出 8.52 秒，峰值 RSS 139,132,928 字节。
- 前 2,500 条为 2,490 条完整、9 条仅结构、1 条部分恢复，只有第 2,480 条
  状态变化。对比 7,470 份既有产物，7,320 份逐字节一致。150 份源码变化中，
  32 份经词法作用域对比只改变临时名，118 份有结构变化，代表性的变化包括
  分支赋值恢复为条件表达式及原生短路。三处代表性方法做了 195 组新旧行为
  对照。这些对照未覆盖全部变化方法。2,102 份 mjs 通过语法检查。
  前两段耗时 141.32、40.12 秒，峰值 RSS 258,031,616、231,997,440 字节。
- 第 2,501–3,000 条首次按当前实现复扫，490 条完整、10 条拒绝。
  前 3,000 条合计 2,980 条完整、9 条仅结构、1 条部分恢复、10 条拒绝。
  本段耗时 36.25 秒，峰值 RSS 163,414,016 字节。
  54 项固定编译测试及 11 项定向 CTest 通过。对比、语法与运行证据见
  `build/review/chat-basic-next/` 的 `verified/final-2500-comparison.json`、
  `verified/current-3000-summary.json`、`verified/changed-behavior.log`、
  `verified/drift.log`、`record-smoke.log`、`compiled.log` 和 `final-native.log`。
- 新区间按记录顺序的首条拒绝是第 2,586 条 `TopBarCardDataManager`（5573783），
  方法 5573981 在绑定构建阶段拒绝。第 1,643 条的默认 CLI 部分输出仍
  由宿主能力配置决定。

### 第 2,586 条 TopBarCardDataManager 的前向布局与捕获作用域（2026-11-23）

1. **根因是否共用。** 方法 5573981 的环境在 PC 224 创建，循环内 PC 546
   初始化捕获的列表，PC 556 创建写入该列表的闭包，PC 618 直接读取列表。
   循环换代证明已经识别该槽为 body-reset。旧前向拓扑排序交替安排多条就绪
   路径，在这段连续执行的字节码之间插入标签块，使声明留在合成子作用域，
   读取落在它外面。独立的 `BuildPhasedCellLifetimes` 正确拒绝。
2. **还会在哪里触发。** 同一前向布局用于普通、循环和异常投影。
   24 个初始探针覆盖 `for`、`while`、三种异常上下文、`let`/`const`
   闭包和 O0/O2。4 个 `for` + `finally` 变体从绑定拒绝变为完整。
   4 个捕获同级 `catch` 参数的 `for` 变体仍在分阶段方法准备处拒绝，
   未到达本次修复的布局。原生回归在两个可同时就绪的走廊验证标签边界，原有
   汇合、多根、嵌套异常出口和规模用例继续校验原始边的执行顺序。
3. **哪些条件下可直接复用。** 当前节点的唯一正常后继满足全部入边依赖时，
   直接继续该路径。其他节点按原就绪队列顺序排布。嵌套异常出口仍要求可跳出的
   原始标签，跨激活入口的共享后继仍按原验证拒绝。固定 O0/O2 各通过 240 组
   Node 对照，验证每轮闭包私有列表、对象及异常身份和正常、`continue`、异常
   路径的清理次数。原生布局另有 56,832 组边事件及 640 组嵌套出口对照通过。
4. **是否由同一机制覆盖。** 只改变 `BuildForwardForestLayout` 中的拓扑就绪
   顺序，构造和验证仍消费原有控制投影及标签区间。独立的边、生命周期、初始化、
   捕获、异常状态校验全部保留。时间和空间仍为 O(V+E)，新增即用即释放的
   线性就绪队列。这个规则约束线性执行的排布，分支间确实需要跨源码块的绑定
   仍需独立的声明放置证明。

- 另一个 O2 探针把可能抛出的 getter 放在 `finally`。当地 SDK 对 continue
  路径生成的 PC 48 属于处理器 118，PC 122 再抛入 131，控制进入第二份清理，
  与 Node 直接运行原 JS 的异常轨迹不同。同类 `while` 在修复前已出现这项
  差异。锁定 ABC 的异常边和 Node 的源级对照分别记录在
  `build/review/topbar-card-next/for-finally-O2.decoded.txt` 和
  `while-runtime.log`。真实 Ark 运行仍待验证。
- 目标 record 的 25 个方法完整，源码 22,350 字节。Node 宿主桩执行实际
  RPC 回调，检查空响应、空列表、独立标签页列表、对象身份及原始异常中止。
  真实 Ark 设备未运行，位置表仍为空。定向导出 7.66 秒，峰值 RSS
  125,075,456 字节。
- 前 3,000 条重新导出，2,981 条完整、9 条仅结构、1 条部分恢复、9 条拒绝。
  仅第 2,586 条状态变化。8,943 份既有产物中 8,934 份逐字节一致，
  9 份源码的标签布局或临时归属发生变化，位置表一致。2,587 份 JavaScript
  通过语法检查，Pako 的 120 组新旧及 Node zlib 对照通过。其余变化源码
  未逐一做运行对照。三段分别耗时 124.56、41.33、43.32 秒，峰值 RSS
  254,787,584、227,917,824、160,989,184 字节。55 项固定编译和 9 项定向
  CTest 通过。证据位于 `build/review/topbar-card-next/` 的
  `verified/final-3000-comparison.json`、`scope-path.log`、`layout-runtime.log`、
  `record-smoke.log`、`compiled.log`、`native-final.log` 和 `verified/pako.log`。
- 后续按顺序处理第 2,660 条 `GroupAnnouncementOrWelcomePage`（5654173）。
  方法 5654554 在 PC 773 拒绝调用前的成员引用放置。

### 第 2,660 条 GroupAnnouncementOrWelcomePage 的构造归属（2026-11-23）

1. **根因是否共用。** 方法 5654554 在 PC 773 报成员引用失败。构造依赖
   最先缺失了数组臂内的私有子对象。PC 528 的对象分配临时放在 PC 539 的
   字段基底读取，旧索引把该位置当成外部所有者。字段定义反过来又属于对象，
   形成环。数组臂只统计到 2/21 个事件。四个独立编译的 O0、O2 输入和
   第 2,723 条 `CommonTitleBarComponent` 都在修复前追踪到同一成环条件。
   `AGENTS.md` §1a 现要求用修复前的证据确认这种共性。证据见
   `build/review/group-announcement-next/initial-record.log`、
   `trace2-*.log` 和 `trace-common-title.log`。
2. **还会在哪里触发。** 24 个编译探针覆盖直接数组实参、嵌套在另一个实参
   中的数组、条件标题、普通字段、条件字段、可选调用字段和 O0/O2。
   基线 8 个通过、16 个拒绝。修复后 20 个通过。剩余 4 个 O0 可选调用
   变体仍拒绝。用临时追踪移除初始归属环后，内层对象进入候选，外层
   `Domain` 仍未发布完整的成员实参。后续需要检查可选调用内部完整 phi
   与外部构造域的合成。复现见同目录的 `probes/optional-*-O0.js` 和
   `reparent-optional-O0.log`。`PluginComponent` 的条件对象构造也采用
   了同一机制，两处原有构造语句恢复为初始化表达式。
3. **哪些条件下可直接复用。** 字段必须已由字面量计划归属于该分配，且
   使用确实是该字段的基底。依赖拓扑采用现有外部使用统计，原生放置仍由
   `Native` 检查，原事件覆盖、依赖和执行次数校验仍生效。固定 O0/O2
   各通过 134 组 Node 对照，检查接收者、callee 替换、字段顺序、惰性、
   闭包捕获及抛出的对象身份。反例在字段写入前公开对象，验证此时的字段集
   和最终两个元素的共享身份。固定复现见
   `tests/fixtures/isa/selected_construction_bases/`。
4. **是否由同一机制覆盖。** `ConstructionDependencies` 的使用统计和
   依赖拓扑共用字段基底归属判断，构造候选仍在确认最终放置和完整事件覆盖后
   才可发布。已有 CFG 和表达式复验继续核对相同的原始事件。新判断按使用和
   操作线性访问，复用原有索引和存储。

- 目标导出 126 个方法、42,586 字节 mjs。Node 宿主桩从实际
  `buildNavigationBar` 执行更新、初次构造和参数重算，共验证 54 种输入和
  异常组合。真实 Ark 宿主未运行，两份位置表均为空。定向导出 12.02 秒，
  峰值 RSS 132,136,960 字节。证据见 `record-smoke.log` 和 `final-target.log`。
- 前 3,000 条复扫得到 2,983 条完整、9 条仅结构、1 条部分恢复、7 条拒绝。
  第 2,660 条和第 2,723 条转为完整。8,943 份既有产物中 8,942 份逐字节
  一致。唯一变更是 `PluginComponent.ets`，从实际源码抽出的两处变更回调
  通过 112 组 Node 新旧对照。2,543 份 mjs 通过语法检查。三段耗时
  131.04、44.03、46.58 秒，进程峰值 RSS 246,431,744、232,718,336、
  158,089,216 字节。56 项固定编译测试通过。9 项定向 CTest 中 7 项通过，
  两项与同版基线一致，分别是 `literal_arm_view_test` 的求值计划断言
  和 `literal_field_forests_source_test` 的拒绝诊断断言。证据见
  `final-3000-comparison.json`、`poster-smoke.log`、`syntax.log`、
  `compiled.log`、`native.log` 和 `baseline-native-*.log`。
- 下一条拒绝为第 2,709 条 `CommonBCBottomFloatComponent`（5696546）。
  方法 5697708 在 PC 416 报求值计划义务 14，实际消费者是操作 215。

### 第 2,709 条 CommonBCBottomFloatComponent 的同臂选择续接（2026-11-23）

1. **根因是否共用。** 方法 5697708 的 PC 416 是加法。计划先发现外层条件
   真臂内的可选读取、保留该值的空值合并及另一个可选读取。第一个选择向下一
   个谓词的逻辑续接已登记，同臂续接索引因而跳过它。它无法与另外两个选择
   一起通过 `joint_closure`，联合使用证明未发布。复验从已发布证明重建外层
   条件时失去第一个谓词的转交，余下选择在汇合处拒绝。独立 O0/O2 样例追踪
   到同一条 `Domain` 汇合断言。证据见 `build/review/bottom-float-next/`
   的 `trace-record.log`、`regions-probe.log` 和 `closure-probe.log`。
2. **还会在哪里触发。** 64 个编译探针交叉测试普通读取、可选读取、空值合并、
   左右操作数、外层条件和成员调用。基线两个组合探针失败，修复后全部通过。
   另 12 个探针覆盖三个同臂操作数、计算成员键、箭头函数、循环、`try/catch`
   和 `await`。前三类及循环在 O0/O2 都从同一断言失败转为完整。`try/catch`
   和 `await` 的四个变体仍在分相调用引用放置处拒绝，需要另外证明跨异常或
   恢复边的参数求值。对应复现与诊断在 `additional/` 和 `additional.log`。
3. **哪些条件下可直接复用。** 谓词续接与同一外层臂的线性正常路径必须
   指向同一后继选择。被测试且保留的值仍需完整的联合使用证明。两个独立
   选择继续要求共同的求值根，整个区间仍需逐项证明成员读取、操作数、条件
   惰性及异常顺序。回归把两个额外用例加入现有算术实参套件，覆盖双臂、
   getter 改写成员引用、强制转换和原异常身份。套件 O0/O2 共通过 16,128
   组对照，计算成员键、箭头、循环及三个操作数另有 1,184 组行为对照。
4. **是否由同一机制覆盖。** `IndexSelections` 同时保留已证的谓词续接和
   同臂作用域，计划生成与复验都消费同一索引规则。`Domain`、联合使用校验
   和构造臂的原始事件覆盖检查继续要求各次执行位置及依赖成立。复用原有的
   线性索引及按需分配的同臂标记，无逐选择的全图扫描。

- 目标 91 个方法完整，输出 28,110 字节 mjs。实际描述回调从生成源码提取，
  Node 宿主桩在更新、构造和参数重算三条路径通过 2,136 组对照。包含两次
  模型读取返回不同对象、空值、原始异常和字符串转换。真实 Ark 宿主未运行，
  位置表仍为空。定向导出 25.93 秒，峰值 RSS 115,572,736 字节。
- 前 3,000 条复扫得到 2,984 条完整、9 条仅结构、1 条部分恢复、6 条拒绝。
  只有第 2,709 条变为完整，8,949 份既有产物逐字节一致。2,544 份 mjs
  通过语法检查。56 项固定编译测试和 7 项定向 CTest 通过。三段耗时
  139.71、55.33、57.45 秒，进程峰值 RSS 263,995,392、235,929,600 和
  152,764,416 字节。证据见 `final-3000-comparison.json`、`record-smoke.log`、
  `fixed-probes.json`、`additional-runtime.log`、`compiled.log`、`native.log`、
  `nullish-native.log` 和 `syntax.log`。
- 按顺序的下一条拒绝是第 2,718 条 `CommonMsgQuoteComponent`（5720235）。
  方法 5720903 的 PC 239 为 `createobjectwithbuffer`，已经登记为内联到
  PC 296 的属性定义，复验报告该构造事件未被消费。

### 第 2,718 和 2,720 条引用组件的独立字面量归属（2026-11-23）

1. **根因是否共用。** `CommonMsgQuoteComponent` 的 5720903 方法中，
   PC 239 的样式对象被计划为独立字面量，消费点是 PC 296 的父对象字段定义。
   复验在最终放置中重新发现了未发布的外层内容选择，并把这条候选续接用于
   并组，导致原独立字面量的消费证明无法重建。`CommonQuoteComponent` 的
   5728328 方法在 PC 228 和 PC 285 呈现同样的归属变化。修复前的追踪见
   `build/review/quote-next/trace.log` 与 `companion-original.log`。
2. **还会在哪里触发。** 108 个 O0/O2 编译探针交叉验证返回、成员调用、构造、
   普通或条件内容、平铺或嵌套的字段及外层展开。原本完整的 70 个对照仍完整。
   16 个同义务失败中，8 个恢复完整，另外 8 个继续走到外层展开的存储拒绝。
   其余 22 个保留原诊断，其中 18 个为调用引用放置，4 个为展开存储。证据见
   `probe-comparison.json` 与 `probes/`。
3. **哪些条件下可直接复用。** 正常线性走廊仍可直接用于构造依赖。复验把
   某个选择跨臂接入走廊前，必须检查该选择的原始汇合值已由该分支发布。
   子对象终点仍要证明原始消费、字段归属和求值区间。新增 O0/O2 的返回和
   构造回归同时注入 getter 异常，检查构造器身份、字段描述符、嵌套对象和
   继承 setter。原始实现复现义务 17，修复版完整套件通过 960 组对照。
4. **是否由同一机制覆盖。** `IndexObjectGroups` 在构建时使用候选选择，
   在复验时从同一个 `logical_values` 发布结果恢复允许使用的选择续接。
   复验仍检查所有已发布选择、对象及字段事件的消费和区间。实现复用原有的
   线性索引，无额外图扫描或缓存。外层展开仍需独立完成原生存储证明。

- 两条分别导出 72 和 70 个方法，生成 21,148 和 20,066 字节 mjs。实际
  引用文本回调通过 940 和 920 组 Node 宿主桩对照，覆盖更新、构造、复用、
  参数重算及异常顺序。实际 Ark 宿主未运行，两条的位置表均为空。第 2,718
  条定向导出 25.77 秒，峰值 RSS 115,769,344 字节。
- 前 3,000 条复扫得到 2,986 条完整、9 条仅结构、1 条部分恢复、4 条拒绝。
  仅第 2,718 和第 2,720 条变为完整。8,952 份既有产物逐字节一致，2,546
  份 mjs 通过语法检查。三段耗时 139.59、54.49、56.86 秒，进程峰值 RSS
  241,680,384、233,750,528、150,732,800 字节。56 项固定编译测试通过，
  9 项定向 CTest 中 8 项通过。`literal_field_forests_source_test` 的原有
  拒绝诊断断言也在修复前复现。证据见 `compiled.log`、`native.log`、
  `baseline-native-fields.log`、`final-3000-comparison.json`、`syntax.log`、
  `record-smoke.log`、`companion-smoke.log` 和 `final-target.log`。
- 下一条为第 2,757 条 `CommonStageViewModel`（5788546）。方法 5790833
  在 PC 2457 的 `callthis1` 拒绝成员引用。此前两个可选调用分别进入内外
  两层字面量字段，实际归属与执行顺序还需验证。字节码追踪在
  `build/review/common-stage-next/5790833.decoded.txt`。

### 第 2,757 条 CommonStageViewModel 的分相嵌套字面量字段（2026-11-23）

1. **根因是否共用。** 方法 5790833 的成员调用在 PC 2457 消费 PC 2242
   创建的外层实参。PC 2260 的子对象在旧证明中能作为外层字段的前序事件，
   PC 2277 的子字段 Commit 没有归属。外层字段的扫描把它当成无法解释的根
   事件，拒绝恢复原成员引用。独立 SDK 探针与 `ExternalMars`（5976224）
   的 `setupAnimationPlayer` 也在扫描时拒绝嵌套对象的字段 Commit。
   见 `build/review/common-stage-next/trace-record.log`、`trace-probe.log`
   和 `external-mars-baseline.log`。
2. **还会在哪里触发。** 24 个 O0/O2 探针交叉验证本地和导入的提供者、
   平铺与嵌套实参、同步、`await` 和 `try/catch`。8 个分相嵌套变体从成员
   引用拒绝转为完整，其余 16 个保持完整。对象内数组和数组内对象的 4 个
   O0/O2 变体也从分阶段存储拒绝转为完整。带计算键与展开的 6 个变体仍
   由原始字面量计划拒绝。规模探针对应另一种 `input.track?.(value)` 形式，
   200、201、400 个字段仍拒绝成员引用，800 个字段仍触发方法内存限制。
   两版分类一致，修复后耗时分别为 0.10、0.09、0.19、0.13 秒，不能用来
   推断完整恢复的扩展性。证据见 `extra-probes.log`、`sizes.log` 和
   `sizes/` 的成对清单。
3. **哪些条件下可直接复用。** 子对象必须由字面量计划认定，排除自己的字段
   基底后只剩父字段的原始存储值消费。外层成员查找、子分配、每个原始字段
   Commit、父字段提交和调用保持认定的顺序。额外观察必须留在原位置。测试
   覆盖三层嵌套、数组混合、先公开子对象再组装实参、callee 替换、捕获的值
   和异常身份。O0/O2 回归共通过 472 组行为对照，复现保留在
   `tests/integration/phased_nested_literal_fields.mjs`。
4. **是否由同一机制覆盖。** `IndexLiteralFieldCandidates` 一次索引真实的
   单消费存储边。`Derive` 按原字段顺序迭代验证整个构造子树，继续使用已有的
   效果前驱、捕获状态和运算树复验。子字面量作为父字段中的原有保留值赋值
   执行一次，表达式和流校验消费同一份字段证明。索引与栈空间线性，各字段
   和各前序根在一次推导中至多消费一次。超出当前字面量表示或分相条件的变体
   仍需各自的源语义证明。

- 目标记录 102 个方法完整，输出 74,158 字节 mjs。`selectRtcCallType`
  的实际生成方法通过 140 组 Node 宿主桩对照，检查选项列表、回调、原
  接收者和异常顺序。`ExternalMars` 的 51 个方法完整，输出 23,716 字节 ets。
  从生成代码提取的 `setupAnimationPlayer` 通过 9 组对照，覆盖加载成功、
  同步抛错、异步拒绝和两类回调。真实 Ark 宿主未运行，两条位置表为空。
  目标定向导出 8.94 秒，峰值 RSS 142,540,800 字节。
- 前 3,000 条复扫得到 2,988 条完整、9 条仅结构、1 条部分恢复、2 条拒绝。
  第 2,757 和 2,916 条状态变化，8,958 份既有源码和位置产物逐字节一致。
  2,547 份 mjs 通过语法检查。三段耗时 132.78、47.19、50.18 秒，峰值
  RSS 249,757,696、237,944,832、157,925,376 字节。56 项固定编译测试
  通过。10 项定向 CTest 中 9 项通过，`literal_field_forests_source_test`
  的拒绝诊断断言与基线一致。证据见 `final-3000-comparison.json`、
  `compiled.log`、`native.log`、`nested-integration.log`、`syntax.log`、
  `record-smoke.log` 和 `external-mars-smoke.log`。
- 下一条拒绝为第 2,891 条 `SocialRecentTransferViewModel`（5955239）。
  清单给出 `RecordProgramError::kInitializer`，仍需定位首次失败的初始化义务。

### 第 2,891 条 SocialRecentTransferViewModel 的未初始化模块导出（2026-11-23）

1. **根因是否共用。** 第 2,891 条的模块槽 0 对应 `SocialRecentTransferUserModel`，
   原始 9 个方法均无该槽的读写。分相入口树要求每个内部导出槽都有可执行声明，
   因而报 `RecordProgramError::kInitializer`。常规入口的首次存储检查对等价
   的无写入槽也报同一错误。SDK 独立样例复现这两条路径。锁定的 Ark 运行时
   将未写入的槽保留为 `Hole`，普通 `let` 声明产生的 `undefined` 存储可观察。
2. **还会在哪里触发。** 36 个 SDK 探针覆盖 `declare const`、`declare class`、
   命名类型导出、导出别名及普通和 `try/catch` 模块入口。12 个恢复完整，20 个
   保持完整。4 个命名类型加 `try/catch` 变体在更早的模块别名证明失败，具体
   缺口是分相入口的绑定证明。见 `build/review/recent-transfer-next/probes.log`
   与基线、修复后的成对清单。
3. **哪些条件下可直接复用。** 导出槽没有真实读写，导出名及槽位仍可由元数据
   证明，且目标支持 ArkTS 环境声明。18 个 API 12、14、18 的 O0/O2 源码往返
   对照验证导出别名、其他槽的存储顺序和独立的全局读取。6 个对照验证真实的
   `undefined` 初始化仍生成 JavaScript，并由 Node 检查模块导出值。见
   `tests/integration/uninitialized_module_exports.mjs`、`ambient-regression.log`
   和 `ambient-baseline-regression.log`。
4. **是否由同一机制覆盖。** 记录树的常规放置和分相入口共用同一份未初始化槽
   表。现有函数家族和类成员遍历检查这些槽的绑定使用，输出按已验证的模块
   名称和导出表生成 `declare let`。分相入口通过符号索引核对声明所有权，
   避免逐条语句重扫所有槽。已有绑定的声明缺失和未能放置的写入仍会拒绝。

- 目标的 9 个方法完整导出，输出 4,239 字节 ArkTS。API 14 回编译保留全部
  6 个本地导出、其余槽的读写次数和目标的独立全局读取。查询与删除等路径
  通过 16 组 Node 宿主桩对照。实际 Ark 宿主未运行。
- 前 3,000 条复扫得 2,989 条完整、9 条仅结构、1 条部分恢复、1 条拒绝，
  只有第 2,891 条转为完整。8,964 份既有源码及位置产物逐字节一致，2,547
  份 mjs 通过语法检查。三段扫描耗时 136.19、47.72、50.67 秒，峰值 RSS
  255,098,880、232,882,176、155,189,248 字节。56 项固定编译测试及
  12 项定向 CTest 均通过。证据见 `final-3000-comparison.json`、
  `syntax.log`、`compiled.log`、`native-final.log` 和 `ambient-ctest.log`。
- 下一条拒绝为第 2,905 条 `ContactsNewFriendModuleHelper`（5969042）。
  方法 5969683 的迭代器关闭入口证明报 `CloseEntryError::kGuard`。已有
  原始指令追踪，后续根据路径证据定位守卫的首次失败条件。

### 第 2,905 条 ContactsNewFriendModuleHelper 的迭代器关闭状态归属（2026-11-23）

1. **根因是否共用。** `filterContactRecommend` 的迭代器关闭守卫在工作
   PC 817，执行臂在 PC 825 将 `true` 存入 r4，随后于 PC 846 复制到 r11。
   旧证明登记了实际写回 r11 的复制。状态校验沿 SSA 追溯到 r4 后发现该
   写入没有归属，报 `CloseEntryError::kGuard`。对现有 `iterator_protocol`
   夹具做等价寄存器改写，在退出关闭的状态写入处复现同一拒绝。
   证据见 `build/review/contacts-new-friend-next/trace-target-2.log` 和 `red.log`。
2. **还会在哪里触发。** 普通退出和异常退出都可携带跨寄存器的关闭状态。
   夹具覆盖两种退出、寄存器重编号、1、2、200、201、400 和 800 次复制，
   并检查执行后仍关联原来的 `Break` 或 `Throw`。同步、异步、外层
   `try/catch`、跨异常边存活的变量和多种退出方式组合的 144 个
   API 14 O0/O2 探针没有生成该状态传递形态。70 个完整和另外 74 个拒绝
   的状态及诊断均一致。见 `probes.log`、`fixed-probes.log` 和 `adverse.log`。
3. **哪些条件下可直接复用。** 原始 `true` 写入须在守卫的执行臂上，支配
   通过纯 SSA 复制抵达的实际状态写回。闭合状态仍须保持私有。将该值写入
   可观察的全局变量，或把证明中的实际写回点换成更早的字面量写入，都会
   被拒绝。原有初值为 `true`、复位、错误接收者和反向 `done` 判断的反例
   继续验证。
   阶段级变体见 `tests/unit/source/close_entries_test.cc`。
4. **是否由同一机制覆盖。** `Derivation` 在已有的依赖索引中传播字面量
   写入来源。构建和独立复验均使用 `StateIndex` 登记状态归属，并让
   `State` 验证实际使用。完成证明继续读取原来的状态写回点和原始异常边。
   每个 SSA 值只增加一个可选来源字段，每个关闭只检查守卫的后继，无额外
   的复制链重走。未经独立验证的其他迭代器协议仍按各自的语义约束证明。

- 目标的 29 个方法完整导出，源码 12,456 字节。实际生成的
  `filterContactRecommend` 通过 2,304 组 Node 宿主桩对照，覆盖耗尽、提前
  退出、异常优先级、`return` 接收者与热修复分支。定向导出耗时 8.07 秒，
  峰值 RSS 128,991,232 字节。实际 Ark 宿主未运行，两份位置表仍为空。
- 前 3,000 条复扫得 2,990 条完整、9 条仅结构、1 条部分恢复，只有第
  2,905 条转为完整。8,967 份既有源码及位置产物逐字节一致，2,548 份 mjs
  通过语法检查。三段扫描耗时 132.74、34.73、37.93 秒，峰值 RSS
  248,528,896、230,522,880、164,675,584 字节。56 项固定编译测试和
  19 项定向 CTest 均通过。证据见 `final-3000-comparison.json`、`syntax.log`、
  `compiled.log`、`native.log` 和 `record-smoke.log`。
- 第 3,001 至 3,200 条复扫得 186 条完整、14 条拒绝。与修复前同批次相比，
  558 份既有产物逐字节一致，拒绝状态和诊断一致。下一条为第 3,011 条
  `EmotionPreviewPage`（6072046）。方法 6072505 在 PC 244 的成员调用
  进入 PC 248 的属性定义时，复验报 `EvaluationObligation::kLogicalJoin`。
  证据见 `next-200-comparison.json`、`next-200/manifest.json` 和
  `build/review/emotion-preview-next/6072505.decoded.txt`。

### 第 3,011 条 EmotionPreviewPage 的嵌套成员调用归属（2026-11-23）

1. **根因是否共用。** 方法 6072505 的可选链汇合保留原始内层调用 op 65
   作为使用锚点。整个调用的求值区间由外层 op 98 拥有，原始调用已包含于
   该区间。`VerifyLogicalValues` 按两个调用 ID 是否相同判断归属，区间通过
   复验后仍报 `kLogicalJoin`。36 个独立 SDK 双段链变体在同一断言失败。
   证据见 `build/review/emotion-preview-next/trace-owner-target.log` 和
   `check-probe-obligations.log`。
2. **还会在哪里触发。** API 14 O0/O2 的 72 个探针涵盖返回值、对象字段、
   带闭包的实参对象、本地或构造所得的内层接收者和外层调用链。36 个双段
   变体全部恢复，36 个单段对照保持完整。API 12 的长期回归同时覆盖三段链，
   以及 getter 中替换已读取的内外层方法。其他分相求值仍由其原有证明处理。
3. **哪些条件下可直接复用。** 原始使用锚点须通过独立的联合选择复验，且
   沿真实单消费关系进入同一个已验证的成员引用区间。区间仍检查选择的惰性、
   接收者、求值顺序和唯一归属。`logical_reference_ownership.mjs` 更新后通过
   10,200 组 O0/O2 对照。已有的锚点、接收者、谓词和闭包前缀篡改测试通过。
4. **是否由同一机制覆盖。** 复验使用 `ReferenceRouteIndex` 已构造的根索引
   对齐原始调用与最终区间。每份联合选择只查一次根，无需重建或遍历调用链。
   证明中保留原始值及其外围区间的两个身份。合成规模探针覆盖 2 至 400 段，
   均从同一拒绝变为完整。200、201 和 400 段的导出分别为 0.122、0.122、
   0.259 秒，峰值进程 RSS 分别为 37,699,584、37,502,976、74,530,816 字节。
   见 `scale.log`。

- 目标 129 个方法完整导出，生成 52,064 字节 ArkTS。API 14 回编译保留原
  ABC 版本、16 个模块请求、27 个导入绑定和 6 个本地导出。实际生成的
  `mTorch` 字段表达式通过 408 组 Node 对照，覆盖空值、接收者身份和异常顺序。
  定向导出耗时 8.48 秒，峰值 RSS 136,364,032 字节。实际 Ark 宿主未运行，
  两份位置表仍为空。
- 56 项固定编译测试通过，15 项定向 CTest 中 14 项通过。原生
  `logical_reference_routes_test` 的宽字段断言在修复前后同位置失败，均为
  `routes 0 expected 1`。证据见 `compiled.log`、`native.log`、
  `baseline-native-routes.log`、`rebuilt-module.log` 和 `record-smoke.log`。
- 前 3,200 条复扫得 3,177 条完整、9 条仅结构、1 条部分恢复、13 条拒绝。
  只有第 3,011 条转为完整，9,528 份既有源码及位置产物逐字节一致，2,700
  份 mjs 通过语法检查。四段耗时 120.44、34.43、37.41、20.20 秒，最大
  进程峰值 RSS 255,492,096 字节。见 `final-3200-comparison.json` 和
  `syntax.log`。下一条为第 3,031 条 `ExtHubCenter`（6085805），方法
  6086454 在记录源码打印时拒绝，尚待定位首个打印约束。

### 第 3,031 条 ExtHubCenter 的类发布提交（2026-11-23）

1. **根因是否共用。** 方法 6086454 的 class-self 证明已覆盖原始类分配、
   类内初始化和静态初始化。原始发布 op 49 的写入 `Before` 映到求值点 191，
   类的静态 Commit 179 支配它。旧复验在 191 直接查定义，赋值的成功边上
   才有定义。48 个独立 SDK 变体在相同断言失败。见
   `build/review/exthub-center-next/trace-public-target.log` 和
   `check-probe-obligations.log`。
2. **还会在哪里触发。** 144 个 API 14 O0/O2 探针交叉覆盖本地和导出的类、
   类表达式、静态字段、静态块、getter、捕获类的闭包和同一模块的后续类。
   48 个同因拒绝恢复，80 个完整对照保持完整。16 个其他变体仍在更早的
   `ClassInitializerError` 拒绝，未抵达发布校验。API 12 的 O0/O2 固定回归
   同时覆盖私有类、已初始化的兄弟类与静态阶段抛错。
3. **哪些条件下可直接复用。** 实际提交必须保留原始写入位置、原始类值和
   绑定定义，静态 Commit 须先于写入 `Before`，`Before` 须支配提交。公开
   发布须有唯一的定义，保留的私有缓存仍须证明其专用存储。提前发布或移除
   定义的原始证明时复验拒绝。见 `class_initializer_captures.mjs`、
   `class_self_enclosure_checks.cc` 和 `antitamper.log`。
4. **是否由同一机制覆盖。** `VerifyClassInitializationRecovery` 在已有
   定义遍历中以原始操作索引发布和私有缓存端口，并共用写入身份检查。声明
   可在同一点完成，赋值复用实际提交，均无需重建路径、猜测相邻事件或扩大
   现有流图。原始异常边和静态初始化成功边继续按独立端口校验。

- 65 个方法完整导出，生成 36,180 字节 mjs。24 组 Node 宿主桩检查覆盖类
  身份、未导出的类捕获、静态初始化异常、后续发布和实际静态方法调用。
  API 14 SDK 的 JS 前端拒绝带引号的导出名，在验证副本中将 5 个同名导出
  改写为等价标识符后重编译，ABC 版本、65 个方法和完整模块表保持一致。
  实际 Ark 宿主未运行，位置表仍为空。定向导出 8.04 秒，峰值 RSS
  135,888,896 字节。见 `record-smoke.log`、`target-recompile.log` 和
  `target-recompile-normalized.log`。
- 56 项固定编译测试通过，26 项定向 CTest 中 25 项通过。`binding_interference_test`
  的 385 行存储选择断言在修复前同位置复现，新增提交证明的 14 项原生测试
  全部通过。见 `compiled.log`、`native.log`、`baseline-binding-interference.log`
  和 `antitamper.log`。
- 前 3,200 条复扫得 3,178 条完整、9 条仅结构、1 条部分恢复、12 条拒绝。
  仅第 3,031 条转为完整，9,531 份既有源码及位置产物逐字节一致，2,701 份
  mjs 通过语法检查。四段耗时 125.93、34.74、37.54、20.60 秒，最大进程
  峰值 RSS 248,889,344 字节。见 `final-3200-comparison.json` 和 `syntax.log`。
  下一条为第 3,058 条 `FHDataHelper`（6109097），方法 6111525 在 PC 6547
  的环境更新证明拒绝，还需区分词法激活和异常边上的环境传递。

### 第 3,058 条 FHDataHelper 的异常环境汇合（2026-11-23）

1. **根因是否共用。** 方法 6111525 在 PC 6547 的 Catch 汇合了不同的真实
   词法深度。例如 PC 1434 的属性读取保留两层，PC 2775 的迭代器关闭结果
   检查保留一层。旧的环境拓扑要求所有入口具有相同身份，随后错误地转去寻找
   环境更新事件。去掉 Hole 比较的保守异常边后仍复现，异常处理器实际保留当前
   解释器帧环境。见 [环境分析](../../../src/analysis/exception_environment.cc)
   和 `trace-comparison-target.log`。
2. **哪里还可能出现。** 终端转抛、返回，以及通过外层处理器退出时都可汇合
   环境。用 API 14 SDK 分别改变闭包捕获层次、单层/嵌套循环、退出方式、外层
   捕获处理和 O0/O2。第一组 108 个变体中 72 个复现环境汇合拒绝，修复后状态
   一致。第二组 108 个变体中 42 个通过之前失败的环境证明，随后在关闭协议阶段
   暴露其他缺口，36 个原可输出记录保持完整，30 个仍停在环境阶段。逐例检查
   其捕获、弹栈和启动路径仍待后续处理。见 `baseline-compiled.log`、
   `current-compiled.log` 和 `terminal-compiled.jsonl`。
3. **可复用条件。** 共同后继不能读取、写入、捕获或挂起并保存当前环境，且
   任一入口拥有足够的局部帧支付最坏路径的弹栈次数。终端路径仍参与 SSA、
   异常传播和标量读取校验。原生回归覆盖寄存器复制、无弹栈损耗的循环、200 /
   201 / 402 组复制，以及弹栈后的词法读取、调试观察、栈不足和含弹栈环路。
   导入、工作环境构建和单独复验均消费同一证明，伪造 Catch 入口身份会被拒绝。
   见 [phased_environment_test](../../../tests/unit/analysis/phased_environment_test.cc)。
4. **是否由一个机制负责。** 异常环境分析在精确分析发生歧义时才建立证明，
   用迭代 Tarjan 和反向拓扑传递计算每个阶段的最大局部弹栈需求，额外时间
   O(N+E)，额外空间 O(N)。真实异常边和处理器入参保留，工作 IR 复用这一需求
   并局部复验边和弹栈条件。需要定位具体分配点的旧清理分析仍使用精确视图。
   对进入有观察者的汇合、先经弹栈合流后再观察同一祖先等情形，仍需精确的
   环境身份或更细粒度的观察证明。见
   [工作环境验证](../../../src/analysis/value_environment.cc)。

- `phased_environment_test` 的最小终端转抛先在原实现上复现拒绝。最终 9 项
  定向 CTest 和 4 项现有源码行为测试通过。`FHDataHelper` 的 79 个方法定向
  导出耗时 8.61 秒，进程峰值 RSS 123,420,672 字节。方法 6111525 单独计时
  33.82 毫秒，结果仍为拒绝。见 `final-native.log`、`source-behavior.log`
  和 `final-target.log`。
- 相对 `b6aea4c6` 复扫前 3,200 条，3,178 条完整、9 条仅结构、1 条部分恢复、
  12 条拒绝，9,534 份已验证源码和位置产物逐字节一致。第 3,058、3,060、3,069
  条的首个诊断推进，记录完整度仍待恢复。四段耗时 119.49、34.88、37.47、
  22.50 秒，最大进程峰值 RSS 263,831,552 字节。证据见
  `build/review/fh-data-helper-next/prefix/final-3200-comparison.json`。
- 继续处理第 3,058 条。当前迭代器关闭入口的区域诊断指向 PC 4442，实际失败
  是关闭读取 PC 2411 的门控证明。PC 2280 的一条边回到迭代头，另一条边进入
  关闭路径。旧逻辑把两个后继块都视为支配读取点，因此找不到绕过边。临时
  实验用边支配代替后继块支配后通过该检查，进一步暴露 `kOwnership`。用删边
  后重新计算可达性的独立测试校验了 152,503 次边和目的点查询。尚需在等价
  循环、正常绕过、异常绕过和非支配反例中复验通用实现。见
  `trace-close-detail-target.log`、`trace-edge-control-target/manifest.json`
  和 `edge-control-oracle.log`。

### 第 3,058 条 FHDataHelper 的关闭门控边支配（2026-11-23）

1. **根因是否共用。** 方法 6111525 的关闭读取 PC 2411 受 PC 2280 的关闭
   分支控制。绕过边返回已有的循环头。该循环头在所有通向读取的路径上，
   返回它的特定边可以完全不走。旧门控把后继块支配当作边支配，误判两条
   边都控制读取。已有关闭夹具把绕过边指向循环头可复现 `kGuard`，API 14
   SDK 独立编译的 O2 双层 `for…of` 和内层 `break` 也复现同一约束。
   见 [关闭入口](../../../src/source/close_entries.cc) 和 `red.log`。
2. **哪里还可能出现。** 同类误判适用于循环回边、同一目标的并行边及经第三
   方入口或异常处理器进入目标的分支。用删边后重算可达性的预言机覆盖三节点
   穷举、随机图和非零入口，对 200 / 201 / 4096 / 65536 节点核对线性计费。
   另检查普通 `switch` 的未匹配边，旧实现通过给每条边加节点得到正确证据。
   [支配分析测试](../../../tests/unit/analysis/dominators_test.cc)
3. **可复用条件。** 在同一入口及完整 CFG 下，边必须是进入其目标的唯一外部
   入边。回边的源已被目标支配，不能作为首次进入目标的证明。只有再满足
   目标块支配观察点，该边才支配观察点。原生反例把一个待完成的 `break`
   改成可能返回循环头，边证明通过后继续因 `kContinuation` 拒绝。独立 SDK
   48 个变体中 1 个 O2 用例从拒绝转为完整，13 个原完整用例的 39 份源码和
   位置产物逐字节一致，34 个维持原诊断。原始与还原源码在 O0/O2 各通过 92
   组 Node 行为对比，涵盖 `next`、`return` getter、调用失败、缺失方法、
   非对象返回值和原异常优先级。见 `guards-final.log`、`source-behavior.log`。
4. **是否由一个机制负责。** [EdgeDominance](../../../src/analysis/dominators.cc)
   复用原支配树，以 O(B+E) 时间和 O(B) 空间索引原始边编号，单查 O(1)。
   关闭证明的正向发现、逆向复验、已删除写入和字面量归属共用查询。`switch`
   复用同一分析，省去拆边图和第二棵正向支配树。异常值域与构造器协议已有
   独立拆边证明，后续复用仍须核对其激活和 SCC 消费条件。

- 最终 10 项关闭入口、关闭边界、支配、`switch` 和耗时回归 CTest 通过。
  方法 6111525 通过 `kGuard`，推进到 `CloseCompletionError::kOwnership`。
  带打点的定向导出耗时 8.13 秒、进程峰值 RSS 128,532,480 字节，该方法耗时
  155.51 毫秒，仍为拒绝。见 `charged-native.log`、`current-target.log`。
- 相对 `2c3093c8` 的前 3,200 条复扫得到 3,178 条完整、9 条仅结构、1 条部分
  恢复、12 条拒绝。9,534 份既有源码和位置产物逐字节一致。仅第 3,058、3,060
  条首个诊断推进。四段耗时 119.96、34.69、37.97、20.96 秒，最大进程峰值
  RSS 259,342,336 字节。清理内存计费后重跑最后 200 条，诊断及 564 份产物
  均与这次复扫一致。见
  `build/review/fh-close-next/prefix/final-3200-comparison.json`。
- 继续处理第 3,058 条的保护范围归属。PC 2411 和 PC 4534 的关闭代码部分
  落在第 6、1 个异常保护范围。其处理器在 PC 6547、5394 弹出环境并保留
  原始异常值，分别转给 PC 6606、5543。已有 `AnalyzeExceptionForwarding`
  证明了这两条路由，也区别了 PC 5952 等会替换异常值的处理器。当前关闭
  边界没有消费该证明，把两个范围归为 `kUserTry`。仅在临时诊断中允许
  这些转发范围与关闭体相交后，仍有 `kBodyExit`。PC 2280 的绕过边到 PC 324，
  这个点同时是内层循环出口与外层循环头。PC 524 的绕过边到当前循环出口
  PC 6793。需要用实际关闭状态与完成端口验证这些边，保持环路、保护范围和
  转发后的异常值一致。见
  `trace-protection-target.log`、`trace-forwarding-target.log` 和
  `trace-body-ports-target.log`。

### 第 3,058 条 FHDataHelper 的迭代器关闭与异常转发（2026-11-23）

1. **根因是否共用。** 方法 6111525 中，PC 2411 和 PC 4534 的关闭代码分别
   横跨第 6、1 个异常保护范围。PC 6547、5394 的处理器保留原异常值并转给
   PC 6606、5543。旧的关闭边界没有消费这份证明，转发投影也要求整个保护体与
   关闭代码分离。同一个保护范围同时包含完整关闭和相交关闭时，两个消费者还会
   给它分配不同角色。最小原生夹具在旧实现中因 `kUserTry` 失败。见
   [关闭边界回归](../../../tests/unit/source/close_boundary_test.cc)、`red.log`
   和 `trace-shared-protection.log`。
2. **哪里还可能出现。** 处理器可以经过多块、弹栈、寄存器复制后转抛，同时受
   外层普通处理器保护。原生夹具覆盖其中的分支转抛及 0、1、201 次复制，反例
   覆盖替换异常值和有副作用的处理器。API 14 的独立 O0/O2 变体改变循环嵌套、
   闭包捕获、退出方式和外层处理器。108 个变体中，42 个通过此前失败的关闭
   证明后在树阶段拒绝，36 个维持完整并保持 108 份产物一致，30 个仍停在之前的
   环境证明。尚未验证通过树阶段的行为。见 `independent-final.log`。
3. **可复用条件。** 处理器必须在所有正常路由上把原始异常值转给同一实际目标，
   处理器本身与关闭代码分离。共享部分属于保护体，关闭结果到目标的物理边和
   转抛边都保留。只有独立复验过的关闭边界与完成端口才能授权相交。原生反例
   伪造一个转发归属并验证独立复验拒绝。见
   [for_of_iteration_test](../../../tests/unit/source/for_of_iteration_test.cc)。
4. **是否由一个机制负责。** [异常转发分析](../../../src/source/exception_forwarding.cc)
   通过 `ForCatch` 提供统一的处理器入口与异常值身份查询。关闭边界消费该证明，
   按方法归一化保护范围角色。区域归属与拓扑用复验后的关闭证明约束投影，继续
   校验真实入口、异常分发和处理器所有权。适用性由异常身份、处理器效果及完成
   端口决定，覆盖同一范围保护多处关闭的情况。

- 11 项定向 CTest 中 9 项通过，包括关闭边界、关闭完成、`for…of` 和性能
  回归。`protocol_topology_test` 和 `protocol_enclosure_test` 在 `f274bbad`
  基线上也在 `protocol_topology_test.cc:118` 失败。见 `composition-native.log`、
  `baseline-topology.log` 和 `baseline-enclosure.log`。
- 相对 `f274bbad` 复扫前 3,200 条，3,178 条完整、9 条仅结构、1 条部分恢复、
  12 条拒绝。第 3,058、3,060 条诊断推进，9,534 份既有完整记录的源码和位置
  产物逐字节一致。四段耗时 124.92、35.05、37.48、21.23 秒，最大进程峰值
  RSS 257,982,464 字节。见
  `build/review/fh-forward-next/composition-prefix/final-3200-comparison.json`。
- 继续处理第 3,058 条。方法 6111525 进入 `for…of` 源码投影，在 PC 3078
  的对应性校验失败，外层树诊断锚点是 PC 311。关闭的两条正常结果边分别从
  PC 2556、2778 到 PC 324，均需提交合流值。实际结构是退出内层后 `continue`
  到外层循环头，现有复制落点索引只接受同一循环的 `break`。待验证共同的
  关闭后跳转与复制顺序，覆盖跨层 `break`、`continue`、不同复制值和外层
  清理组合。目标的 79 方法定向导出耗时 14.13 秒，进程峰值 RSS 146,472,960
  字节，记录仍为拒绝。见 `composition-target.log` 和 `trace-exit-copies.log`。

### 第 3,058 条 FHDataHelper 的关闭复制等价性（2026-11-23）

1. **根因是否共用。** 方法 6111525 的正常关闭出口 PC 2556 和 PC 2778 都进入
   PC 324，给同一个外层合流值提供两种 SSA 表示。后者经过 Catch PC 2613
   的合流、复制和 PC 2641 的合流后，所有输入都回到 PC 1293 的同一值。
   PC 1293 本身与外层循环处于同一 SCC，且确实可能从不同生产者取得值。
   基线将整组保留，遗漏组内的局部等价。用独立构造、通过 SSA 可用性校验的
   循环图在基线上复现同一拒绝。见 `probe-phases.log`、`value-red.log`
   和 [value_phi_test](../../../tests/unit/analysis/value_phi_test.cc)。
2. **哪里还可能出现。** 循环回值经过等价分支、复制和异常处理时，都可能把
   局部合流包进一个含不同来源的 SCC。原生回归覆盖 1、200、201、402、
   4096 段纯复制及两个输入实际不同的反例。API 14 的 72 个独立 O0/O2
   变体覆盖外层 `for`、`while`、`for…of`，及跨层 `continue`、
   跨层 `break`、本层 `break`，分别组合赋值、计算、交换和闭包捕获。
   26 个完整，46 个维持原诊断。其中 13 个在树阶段报告游离表达式，需要
   单独核对原始边身份后才能归为同因。见 `final-fixtures.log`。
3. **可复用条件。** 局部方程的每个非自引用输入必须归于同一已有身份，而且
   该值域须满足原定义的约束。原生回归检查值域变窄时保留原定义。真实现场
   临时放行投影跳转后，原来的两个正常出口通过等价比较，原始关闭与异常端口
   保持可追溯。这一验证只覆盖复制等价阶段。见 `refined-target.log`。
4. **是否由一个机制负责。** [SSA 身份分析](../../../src/analysis/value_phi.cc)
   在已有 Tarjan 结果上增加只读的局部方程求解。按值类归并并索引等待该值的
   方程，避免逐个合流点遍历整张图。关闭的复制比较和阶段保存共同需要身份时
   复用同一查询结果。此证明只授权比较值，复制落点和动态作用域继续独立校验。
   [算法、复杂度与出处](../algorithms.md#read-only-phicopy-identities-and-observation-projection-2026-10-04-rules-89)

- 16 项定向 CTest 通过 13 项。3 项 `for_of_local_transfer` 在基线与当前实现
  均停在 `for_of_iteration_test.cc:207` 的异常转发反例。26 个独立编译的完整
  用例保持 78 份产物逐字节一致，并通过 3,900 组 Node 源码对比，覆盖关闭方法
  缺失、返回对象或原始值、getter 和调用抛出、原异常身份及捕获后读取。
  证据见 `final-native.log`、`baseline-local-*.log` 和 `final-oracle.log`。
- 相对 `13440dd3` 复扫前 3,200 条，3,178 条完整、9 条仅结构、1 条部分恢复、
  12 条拒绝。诊断一致，9,534 份既有完整记录的源码和位置产物逐字节一致。
  四段耗时 122.33、34.72、38.78、22.61 秒，进程峰值 RSS 最大为
  256,212,992 字节。见
  `build/review/fh-exit-copies/prefix/final-3200-comparison.json`。
- 正式版本仍在跨层跳转的落点校验拒绝方法 6111525。只在临时诊断中允许
  跳转后，首次游离复制发生于 PC 524 的边 451。PC 524、780、1070、2280
  的绕过边出现在未限定的关闭结果表，已复验的可达完成状态没有采用它们。
  临时按可达状态屏蔽这四份复制后，下一处游离复制是 PC 2411 的实际异常
  边 2152。后续须让跨层跳转采用关闭后复制的共同落点，区分不可达的绕过与
  可达的异常保存，并检查异常优先级与外层迭代器是否仍处于活动状态。
  正式定向导出耗时 10.82 秒，进程峰值 RSS 145,784,832 字节。
  证据见 `final-target.log`、`probe-unplaced.log` 和 `probe-qualified-target/manifest.json`。

### 第 3,058 条 FHDataHelper 的关闭后复制落点（2026-11-23）

1. **根因是否共用。** 方法 6111525 的 PC 2556、2778 两条关闭结果边通过同一
   份复制等价证明，到达外层循环头 PC 324。旧索引只接受退出当前循环的
   `break`。独立编译的 `while` 与内层 `for…of` 在不同优化级别也有
   相同漏记。O0 夹具中，PC 241 的两个正常结果应向 PC 39 提交合流值，但
   待完成类型是 `continue`，旧源码树留下无落点的复制。
   见 `exhaustion-red.log` 和 `close-units-while-continue-set-O0.log`。
2. **哪里还可能出现。** 对外层循环头、内外层间的普通循环以及多条跳转共用
   一个目标均复验。60 个 O0/O2 基本变体中 48 个从拒绝转为完整，覆盖不同
   `while` 条件、单值和并行复制、附加观察。另 48 个 O0/O2 共享目标变体
   中 36 个转为完整，覆盖两条或三条跳转、不同复制值和中间的普通循环。
   其余拒绝包括外层 `for…of` 的部分入口推导，以及多条路线叠加其他求值
   或控制约束。跨层 `break` 涉及多次关闭时仍需衔接完整的完成链。
   见 `small-placed.log` 和 `multi-cases.log`。
3. **可复用条件。** 成功或缺失关闭方法所得的原始端口必须给出等价的复制顺序，
   源码跳转必须到同一字节码目标。从复制点恢复的跳转须保持当时仍活动的原生
   迭代器，防止把复制放到另一次关闭之前。只有经过完整覆盖校验、且没有任何
   可达完成状态使用的非异常绕过边可以省略复制。带同一物理边的其他可达状态、
   独立正常恢复端口和实际异常边保持证据。现场 PC 524、780、1070、2280
   四个绕过边被排除，PC 2411 的真实异常边仍参与校验。见
   [关闭复制索引](../../../src/source/for_of_emission.cc)。
4. **是否由一个机制负责。** 关闭复制索引使用既有控制树的带类型跳转、动态
   关闭端口和 SSA 并行复制等价，统一生成关闭后的复制和可选恢复跳转。
   树构建与独立检查共用路线，复用旧标号块，让原生关闭先于复制，并保留
   故障时的异常优先级。索引缓存行政性退出路径，扫描每条原始边和每个可达
   完成转移，避免逐个出口反复遍历控制图。
   [源码树检查](../../../src/source/tree_flow.cc)

- 20 项定向 CTest 通过。既有枚举集成用例扩充了 672 组 O0/O2 对比，包含三条
  跳转经同一外层循环头、并行复制、正常耗尽、关闭方法缺失、getter 和调用
  抛出、原始值结果及异常身份。84 个新增完整变体另通过 9,216 组 Node 对比。
  上轮 72 个用例的状态和诊断一致，其中 26 个完整用例的 78 份产物逐字节相同。
- 相对 `3a62b36d` 复扫前 3,200 条，3,178 条完整、9 条仅结构、1 条部分
  恢复、12 条拒绝。第 3,058、3,060 条的诊断推进，9,534 份既有完整产物
  逐字节一致。四段耗时 118.72、34.77、37.44、21.40 秒，最大进程峰值 RSS
  258,211,840 字节。最终构建再验末 200 条，564 份既有产物一致。见
  `build/review/fh-close-locations/prefix/final-3200-comparison.json`。
- 正式版本进入树校验后，在 PC 2411 的关闭 getter 异常边 2152 留下一份真实
  可达的 Catch 合流复制。临时让并行复制与别名复验一起采用较细的 SSA 等价后，
  该复制已通过落点校验，下一处拒绝在 `VerifyForOfRecovery` 的异常目的地
  验证。已证明可原样转抛的第 6 个范围仍把原始 Catch 5415 交给源码阶段查找，
  实际转发目的地 5414 位于另一个关闭体内。后续要在可达完成链上衔接这段转发，
  保留原始异常值、两段物理边以及当时已关闭的迭代器状态。正式定向运行 79 个
  方法耗时 12.65 秒，进程峰值 RSS 145,358,848 字节。记录仍待完整导出。
  证据见 `final-target.log`、`alias-consistent-target/manifest.json` 和
  `trace-resolve-forwarded.log`。

### 第 3,058 条 FHDataHelper 的关闭异常合流身份（2026-11-23）

1. **根因是否共用。** 方法 6111525 在 PC 2411 的 getter 异常边 2152 向 Catch
   PC 2613 传递当前轮的循环值。循环头所在的 SSA 强连通分量含有真正变化的值，
   但其中的 Catch 合流与复制只传递同一个当前值。基线在并行复制和别名复验处
   都使用较粗的分量级等价，留下多余的 Catch 写入。独立字节码夹具通过 SSA
   可用性校验后，在基线同样保留了这份写入。证据见
   `build/review/fh-catch-identity/red.log` 和
   [CatchCarriesCurrentLoopValue](../../../tests/unit/source/exception_copies_test.cc)。
2. **哪里还可能出现。** 任何把循环当前值经复制送入多条抛异常边，并从 Catch
   回到同一循环头的代码，都可能出现组内等价。夹具同时保留正常和 Catch 回边、
   两处真实的抛异常操作，并移动 PC 0、200、201、402 个指令位。另一组在第二次
   调用前写入不同值，必须保留 Catch 槽位。216 个已有的 O0/O2 变体重新对照，
   涵盖普通外层循环、多条跳转、嵌套关闭与转抛，状态和诊断一致，其中 120 个
   完整用例的 360 份产物逐字节一致。这组对照覆盖既有输出。多段透明重抛的
   已关闭状态仍需验证。证据见 `fixture-comparison.log`。
3. **可复用条件。** 局部方程的输入必须归于同一已有身份并满足其值域约束。
   原始 SSA 可用性和原生迭代动态激活校验仍限定别名。当前轮相等时免去可证明
   冗余的 Catch 存储，输入有差异时仍分配槽位。原始入边、操作数和异常分发
   保持在校验范围内。测试还验证伪造身份及把验证结果借给另一份复制计划均被
   拒绝。见 [并行复制复验](../../../src/source/phi_copy_verify.cc)。
4. **是否由一个机制负责。** [SSA 局部方程](../../../src/analysis/value_phi.cc)
   提供已有的细粒度身份。并行复制以同一规则计算和校验根，求值校验把已验证
   结果借给别名和 Catch 存储检查，限定同一图、计划、分析版本和用途表。
   独立入口仍可复验自己的输入。原生回归断言复用后少执行一次并行复制复验，
   且异常存储检查的工作量一致。见
   [复制根校验](../../../src/source/phi_copy_checks.h) 和
   [异常存储复验](../../../src/source/exception_copies.cc)。

- 最终构建的 20 项定向 CTest 中 19 项通过，包含异常复制、别名、枚举关闭及
  性能和规模回归。`phase_reference_test` 在基线 `0d780c24` 和当前实现均在
  `phase_reference_test.cc:191` 失败。证据见 `final-native.log` 和
  `baseline-phase-reference.log`。
- 相对 `0d780c24` 复扫前 3,200 条，3,178 条完整、9 条仅结构、1 条部分恢复、
  12 条拒绝。第 3,058、3,060 条诊断推进，9,534 份旧完整记录的源码和位置
  产物逐字节一致。四段耗时 123.69、35.28、38.64、25.99 秒，最大进程峰值
  RSS 260,587,520 字节。最终构建又验证末 200 条，564 份既有产物一致。
  证据见 `build/review/fh-catch-identity/prefix/final-3200-comparison.json` 和
  `final-200/final-200-comparison.json`。
- 最终构建通过 PC 2411 的 Catch 复制检查，推进至 `kForOfRecovery`，外层
  诊断锚点 PC 311。79 个方法定向导出耗时 8.10 秒，进程峰值 RSS
  147,554,304 字节。记录仍待完整导出。诊断追踪显示，关闭入口 44 的
  getter 异常进入 Catch 5415，原异常从物理转抛边 5313 到同一迭代器的
  关闭入口 48。现有映射把入口 48 当作独立初始状态，待在完成链衔接真实
  转抛并携带已关闭状态。临时接边探测通过异常目的地检查后，树校验仍报告
  所有权问题。下一步需检查共享 Catch、多个转抛边、不同迭代器和同一入口的
  独立异常来源，验证可达状态、异常身份及两段物理边。证据见
  `final-target.log`、`trace.log` 和 `forward-flow-trace.log`。

### 第 3,058 和 3,060 条的关闭状态经 Catch 转抛（2026-11-23）

1. **根因是否共用。** 第 3,058 条方法 6111525 的关闭 getter 抛错后进入 Catch
   5415，物理转抛边 5210:0 到达同一协议的入口 48。旧完成链只能按同一物理边连接
   两个关闭端口，在 Catch 前丢失了已关闭集合。新链从已关闭的来路绕过该次关闭，
   从仍活动的来路正常执行，同一物理入口也保留独立初始状态。定向追踪见
   `build/review/fh-forward-ports/relay-state.log`。独立编译的 O0/O2 嵌套循环
   在 getter 失败转入原样重抛 Catch 时触发同一端口缺口，基线原生回归验证失败。
2. **哪里还可能出现。** 六个实编译方法覆盖同一 Catch 接收关闭失败和普通调用错误、
   两个不同的真实 `throw` 边、连续两层转抛、跨层 `break` 及 `return`。
   O0/O2 各通过 2,392 组 Node 行为对比，涵盖两个转抛分支、getter 和调用异常、
   非对象结果、关闭方法缺失及原错误身份。另 96 个 O0/O2 变体中有 20 个由拒绝
   转为完整，并通过 23,920 组 Node 对比。8 个旧完整变体的 24 份产物相同。
   更换异常、有副作用及环境续接的变体保持原诊断。4 个仅在透明分支读取形参的
   用例通过转抛校验，随后缺少形参投影证明。证据见 `final-probes.log` 和
   [实编译夹具](../../../tests/fixtures/isa/completion_ports/forwarded_close.js)。
3. **可复用条件。** 每段转抛须证明无可见效果且以原异常值终止。使用真实派发边进入
   下一处理器或关闭入口，沿同一动态激活携带已关闭集合。独立普通入口单独保留。
   源码可以省去经过所有权复验的转抛处理器。第 1,643 条 `AlogUtil` 保留的 Catch
   即使符合透明转发条件，也仍是源码中实际的第一个捕获目标。定向复验其已恢复
   源码、位置文件及未恢复成员与基线一致。见 `retained-alog/manifest.json`。
4. **是否由一个机制负责。** [异常转发](../../../src/source/exception_forwarding.cc)
   提供异常身份及处理器路径。[完成端口](../../../src/source/completion_ports.cc)
   用同一状态图资格化真实关闭及转抛路径，沿每条真实边验证适用状态。
   [源码流](../../../src/source/for_of_recovery.cc)复用合格的路由及保护范围，
   保留原始关闭异常事件。转抛验证直接使用已经校验的事件，公开保护体与关闭代码
   相交的权限只来自已验证的关闭边界，处理器本身仍保持独立。

- 第 3,058 条 `FHDataHelper` 和第 3,060 条 `FHHotMarketDataHelper` 定向导出
  均标记完整。`FHDataHelper` 导出 79 个方法，记录源码 59,466 字节，通过
  `node --check`。方法 6111525 墙钟约 269 毫秒，该定向批次峰值进程 RSS
  155,516,928 字节。记录的现有位置文件为空。见 `final-target/manifest.json`、
  `final-target.log` 和 `next-target/manifest.json`。
- 37 项定向 CTest 通过 31 项。`for_of_forwarding` 及其 `scale`、`variants`
  在基线同样失败于 `for_of_iteration_test.cc:207`，`protocol_topology` 与
  `protocol_enclosure` 在基线同样失败于 `protocol_topology_test.cc:118`，
  `phase_reference_test` 与基线同样失败于 `phase_reference_test.cc:191`。
  Node 差分与规模测试已绑定当前构建产物，并重新核对了两项旧夹具的基线状态。
  证据见 `final-ctest.log`、`baseline-forwarding.log` 和 `scale.log`。
- 相对 `e7b56209` 用最终构建复扫前 3,200 条，3,180 条完整、9 条仅结构、
  1 条部分恢复、10 条拒绝。第 3,058 和 3,060 条新完成，9,534 份旧完整产物
  和 `AlogUtil` 的 3 份部分恢复产物逐字节一致。第 3,069 条仍在同一方法触发
  内存限制，诊断缺少原树义务字段。四段并发批次各自的进程峰值 RSS 最大为
  257,966,080 字节。见 `build/review/fh-forward-ports/final-prefix/comparison.json`。
- 下一条按序处理第 3,068 条 `FortuneTabCategoryPage`。方法 6121784 在
  PC 303 的 `callthis2` 调用保留于 PC 139 的成员 getter 结果，属性当前是
  带临时绑定的根。两个实参含闭包及多步对象构造。初步的 16 个独立 O0/O2 变体
  表明普通、调用、条件和闭包实参可通过。对象展开和带赋值的实参复现同一成员
  Reference 拒绝，但暂存原因不同，仍需核对真实参数构造失去内联的第一处条件。
  证据见 `6121784.instructions.jsonl` 及 `build/review/fortune-category/probes.log`。

### 第 3,068 条 FortuneTabCategoryPage 的实参快照归属（2026-11-23）

1. **根因是否共用。** 方法 6121784 在 PC 139 读取外层成员，在实参内保存内层
   调用结果。该结果供空值测试和后续取值使用。成员引用依赖索引按多次读取处理
   该结果，未跟随快照的实际赋值位置，导致实参证明漏掉更早的 getter 和对象字段。
   相同原因在 API 12 的 O0 夹具复现，基线拒绝 `stagedField`。
2. **哪里还会触发。** 28 个 API 14 O0/O2 变体中，23 个由拒绝转为完整，5 个
   原已完整的变体的 15 份产物逐字节一致。涵盖普通和计算成员、嵌套对象、
   单实参和多实参、闭包实参、可选读取、`??`、三元键与 `try`。固定 O0/O2
   夹具通过 12,180 组 Node 行为对照，涵盖 getter 抛错、异常身份、调用接收者、
   求值中的成员替换及已单独观察的值。
3. **哪些前提下可复用。** 使用 `kPredicateSnapshot` 的确切赋值 occurrence
   建立依赖。其它观察读取同一绑定。原有独占、可用性和求值顺序条件继续约束
   成员引用的重建。普通多次观察保留原放置。
4. **是否由同一机制覆盖。** 现有成员引用索引沿快照赋值消费依赖，现有 `Domain`
   复验完整求值区间。快照验证仍核对赋值位置、第一次观察和支配关系。
   生产代码不依赖应用名、固定寄存器或对象字段布局。

- 第 3,068 条仍拒绝完整输出。方法 6121784 的 PC 303 阻塞已解除，失败推进到
  闭包方法 6126453 的 PC 226。闭包的三元实参在同一分支内先选键，再执行查找，
  然后按查找结果选择保留值或构造默认值。中继块 PC 67 的调用已放置为谓词
  快照，纯谓词索引和候选谓词索引都未建立到后续谓词的归属。选择发现的
  纯度检查在此拒绝。20 个相关 O0/O2 变体中 10 个复现。
  同样的查找使用简单键或预先求出的键可通过。后续需证明前置选择与后续谓词
  共享一份完整的求值区间，核对未选分支、异常边和原调用次数。
- 前 3,200 条复扫为 3,180 条完整、9 条仅结构、1 条部分恢复、10 条拒绝。
  第 3,068 和 3,129 条诊断推进。9,540 份既有完整产物和 3 份部分恢复产物
  逐字节一致。单批峰值进程 RSS 最大为 259,162,112 字节。
- 27 项定向 CTest 中 22 项通过。4 项失败在本次修改前复现，另 1 项依赖
  `snapshot_optional_test` 未运行。证据见 `build/review/fortune-category/`
  的 `red.log`、`oracle.log`、`category-checked.log`、`final-native.log`、
  `prefix/comparison.json`、`bridge-target.log` 和 `child-keep.log`。

### 第 3,068 条 FortuneTabCategoryPage 的前置选择与后续谓词求值（2026-11-23）

1. **根因是否共用。** 方法 6126453 的 PC 58 选择查找键。PC 67 调用查找，
   结果保存为谓词快照。PC 76 判断保留结果或执行默认构造。选择发现的中继
   只查询纯谓词祖先，候选谓词索引也沿用快照发布前的根放置，二者均未识别
   PC 67 的实际赋值归属。固定 API 12 `predicatePrefix-O0` 基线在外层成员
   调用拒绝。简单键、预先求值的键及不经过后续测试的调用通过同一基线。
2. **哪里还会触发。** 20 个 API 14 O0/O2 变体覆盖嵌套和并列实参、尾部实参、
   闭包、计算成员、`||` 和 `??`。10 个原拒绝的变体变为完整，10 个原完整
   变体的 30 份产物逐字节一致。57,600 组 Node 差分检查自定义 `.call`、
   接收者、查找结果的真假与空值、构造次数、getter 替换及抛错身份。
3. **哪些前提下可复用。** 前置选择的合并值须由后续谓词唯一消费，或已有
   测试与保留值的联合证明。中继的每个活事件须归属该谓词。共享 `Domain`
   重验原实参和选择区间，快照校验重验赋值与其它读取。独立语句中的提前读取
   和观察仍各自执行。固定夹具及其观察对照通过 13,860 组行为验证。
4. **是否由同一机制覆盖。** `IndexPredicateRoots` 的候选视图沿谓词快照的
   确切赋值 occurrence，和成员引用索引采用同一求值归属。纯谓词视图保持原
   语义。选择发现复用现有候选索引，未增加按语法、寄存器或样本匹配的分支。

- 第 3,068 条完整导出，源码 102,271 字节。前 3,200 条为 3,181 条完整、
  9 条仅结构、1 条部分恢复、9 条拒绝。只有第 3,068 条状态变化。
  9,540 份既有完整产物中 26 份源码变化，涉及已验证条件表达式组合和临时
  绑定命名。其余 9,514 份及 3 份部分恢复产物逐字节一致。26 份变化源码和
  新导出记录均通过 Node 语法检查，其中 9 份只在检查副本上转换了 ArkTS
  的 `import lazy` 语法。抽取四个变化方法的 1,120 组基线行为对照通过。
  整应用 Ark 运行尚未验证。单批峰值进程 RSS 最大为 251,576,320 字节。
- 17 项定向 CTest 通过 13 项。三个基线失败仍分别是快照位置、宽成员路由
  与字面量分支断言，另一个依赖快照位置测试未运行。
- 下一条第 3,069 条 `FortuneTabContent` 已在当前构建复现相同资源诊断，
  方法 6132405 的树构建将 `ExpressionError::kResourceLimit` 折叠为通用
  资源错误。表达式森林入口额度为 62,449 字节，剩余 57,041 字节时申请
  1,059 × 56 字节失败。接下来追踪额度从记录、族到方法的传递及前序方法
  的存活对象，确认哪些容量仍实际占用内存。
- 证据位于 `build/review/fortune-category/` 的 `predicate-prefix-red.log`、
  `predicate-prefix-verified/comparison.json`、`predicate-prefix-verified-oracle.log`、
  `predicate-prefix-verified-variant-oracle.log`、`predicate-prefix-verified-native.log` 和
  `predicate-prefix-changed-methods.log`。下一条证据位于
  `build/review/fortune-tab-content-next/forest-target.log`。

### 第 3,069 条 FortuneTabContent 的类准备存储回收（2026-11-23）

1. **根因是否共用。** 方法 6132405 的 62,449 字节来自记录与类层层传入的
   可用额度。调用点属于 666 个成员的函数族，其所在类有 195 份准备输入。
   `PreparedFamily::Finish` 已销毁完成成员的私有准备数据，但旧额度到整个
   类和创建者都完成后才增加。相同问题在 200 个兄弟类的固定夹具复现。
2. **哪里还会触发。** 同一类的构造器、普通成员、访问器和字段初始化族，
   同一创建者的多个类，以及脚本和模块入口均可消费提前准备的输入。
   新边界测试用同一批已编译类验证原充足额度、可复用已释放内存的额度
   与真实不足额度。Release 定向 CTest 通过 7/7。
3. **哪些前提下可复用。** 只归还 `FileFamily` 已证明不会随树或共享证书
   逃逸的私有区。字段初始化族的准备对象在归还前明确销毁。输出和共享证书
   仍持有其原收费。调用者必须持有原准备额度，借用外层准备的函数族仍由
   外层负责原账。
4. **是否由同一机制覆盖。** 构造、已定义成员和字段沿类完成的共同额度
   归还路径。同一创建者完成每个类后立即复用这份额度。记录和脚本先核对
   提前准备的缴费，再接收总输出收费。原记录上限保持 128 MiB。

- 实际大型函数族入口余量从 10,251,350 增至 18,862,182 字节，方法 6132405
  已越过，记录仍在方法 6139452 的求值规划触发资源限制。前 3,200 条仍为
  3,181 条完整、9 条仅结构、1 条部分恢复、9 条拒绝。9,543 份旧完整产物
  和 3 份部分恢复产物逐字节一致。证据见
  `build/review/fortune-tab-content-next/credit-prefix/comparison.json`、
  `credit-red.log`、`credit-tests.log` 和 `after-credit-target.log`。

### 第 3,069 条 FortuneTabContent 的已验证函数树容量（2026-11-23）

1. **根因是否共用。** 用 192 MiB 记录额度做一次诊断导出，确定剩余阻塞是资源
   而非语义。996 个方法的函数树里，已预留但未使用的容量约 35.17 MB，
   表达式表约 29.86 MB。可用于构建阶段的保守预留一直活到记录输出。
   已有 `OriginalSelectionResults` 固定用例在增加发布容量断言后在基线失败。
2. **哪里还会触发。** 200、201、400、800 个成员的实编译 API 12
   O0/O2 样本全部导出完整。800 成员 O0 对照在打印阶段额度不足，优化后
   在原有额度完整。其余 7 组的 21 份源码和位置产物逐字节一致。8,352 组
   Node 行为对照覆盖构造器、捕获、getter、调用接收者、空值分支和异常身份。
3. **哪些前提下可复用。** 完整函数树及其实际对应关系已验证，树节点由 ID
   对应。只有待回收空间大于需复制空间且临时替换可获额度时才收紧。
   替换期间同时计入新旧缓冲区，保留元素及顺序，不修改部分树。
4. **是否由同一机制覆盖。** 普通及异常函数共用 `FinishFunction` 发布点。
   同一缓冲区替换规则处理表达式、语句、原始位置及其索引。同步更新保留树和
   验证产物所计入的空间，原有工作上限及错误语义由现有检查继续维护。

- 默认 128 MiB 记录额度下，第 3,069 条完整导出 405,872 字节源码。源码及两份
  位置产物与 192 MiB 诊断导出逐字节一致。只在语法检查副本上转换
  `import lazy` 后通过 Node 语法检查，整应用 Ark 行为尚未验证。对应的定向进程
  峰值 RSS 为 205,553,664 字节与 232,882,176 字节。
- 前 3,200 条为 3,182 条完整、9 条仅结构、1 条部分恢复、8 条拒绝。仅第
  3,069 条改变状态，9,543 份旧完整产物和 3 份部分恢复产物逐字节一致。
  12 项定向 CTest 全部通过。
- 下一条第 3,129 条 `FortuneGridComponent` 的方法 6225111 在 PC 275
  拒绝含可选访问和连续空值回退的 `scm` 链式调用。20 个 O0/O2 初步变体中
  19 个完整，一个带 `try` 的 O0 变体在带异常边的成员调用证明中失败。
  是否共用真实方法的首个失败条件仍待核对。
- 证据位于 `build/review/fortune-tab-content-next/` 的 `arena.log`、
  `compact-red.log`、`compact-scale.log`、`compact-scale-oracle.log`、
  `target-comparison.json`、`verified-prefix/comparison.json`、`final-tests.log`
  和 `compact-final-target.log`。下一条的证据位于
  `build/review/fortune-grid-component-next/`。

### 第 3,129 条 FortuneGridComponent 的分支实参归属（2026-11-23）

1. **根因是否共用。** 方法 6225111 的 PC 275 调用中，第三层可选成员访问
   使用带 `||` 的计算键，整个访问又进入外层回退。键选择在 PC 247 的唯一
   消费者是该可选分支的产出表达式。旧索引只追到谓词，未识别该 phi 输入的
   求值归属。第二处位于方法 6228446 的 PC 426。构造参数对象的两个分支各自
   调用 `get`，callee 分别先在 PC 295、362 读取，随后的键选择和空值检查
   仍须归入调用。原发现只接受普通实参的归属，漏接确切的 callee occurrence。
2. **哪里还会触发。** API 12 的 28 个可选计算键/回退变体中 26 个完整，
   21 个由拒绝恢复为完整。两个 `try` 变体仍在异常阶段的成员证据处拒绝。
   20 个分支对象实参变体全部完整，18 个由拒绝恢复为完整。覆盖链式调用、
   计算 callee、多实参、数组或对象成员、闭包及一个或两个条件分支。
   两组共通过 42,780 组行为对照，与固定夹具的 18,960 组分开计数。
3. **哪些前提下可复用。** 唯一的求值祖先可归于原始谓词或原始 phi 臂。
   提前读取的成员须与原调用的确切 callee 一致。区间校验仍重验原接收者、
   短路时跳过的计算键、getter 的一次执行与异常。单独求值的键及仍由语句
   持有的选中值保留其原来顺序。
4. **是否由同一机制覆盖。** `IndexSelectionRoots` 共用一次线性消费者索引。
   统一的前缀发布检查用于条件后缀、谓词续接、决策右侧和逻辑实参。
   `AnimationItem` 曾因候选前缀尚未获准内联便被当成原生表达式而拒绝。
   保留语句归属后记录完整，14 个邻近 O0/O2 对照完整。固定用例覆盖实参、
   右侧计算、选择前缀和独立语句。索引的纯谓词与候选视图覆盖 200/201/400/800
   个节点、反向存储、phi 输入、保留定义和循环等对照。

- 第 3,129 条完整导出 86,740 字节，通过 Node 语法检查。前 3,200 条现为
  3,183 条完整、9 条仅结构、1 条部分恢复、7 条拒绝，只有第 3,129 条改变
  状态。25 份旧源码重新选择表达式形态或临时绑定，旧位置文件与其余 9,521
  份完整产物逐字节一致，3 份部分恢复产物一致。变化源码及新记录的语法均
  通过检查，其中 5 份只在检查副本上转换 `import lazy`。抽取的 5 个真实
  方法通过 2,128 组基线行为比较。定向进程峰值 RSS 为 138,199,040 字节，
  复扫各段最大为 235,585,536 字节。整应用 Ark 行为未验证。
- 20 项定向 CTest 中 15 项通过，4 项原失败分别为 `phase_reference_test`、
  `snapshot_optional_test`、`logical_reference_routes_test` 和
  `literal_arm_view_test`。依赖快照测试的源码检查未运行。
- 下一条是第 3,136 条 `FortuneMixDiscoverCardView`，方法 6254509 在 PC 177
  创建空对象时出现字面量操作数义务拒绝。可见同方法的后续静态调用实参包含
  条件宽度和两个闭包，之后有可选的 `await` 与异常处理。16 个普通、
  `try`、条件 `await` 的初始 O0/O2 对照完整，尚未复现实际义务。
- 证据位于 `build/review/fortune-grid-component-next/`，包括
  `route-moves-target.log`、`header-regions-target.log`、`retained-red.log`、
  `verified-oracle.log`、`verified-variant-oracle.log`、`changed-records.log`、
  `verified-prefix/comparison.json` 和 `verified-native.log`。下一条证据位于
  `build/review/fortune-mix-discover-next/`。

### 第 3,136 条 FortuneMixDiscoverCardView 的私有数组提交（2026-11-23）

- 锁定 ISA 复核确认，方法 6254509 的 PC 177 为 `createemptyarray`，PC 260
  调用 `getInstance`，PC 265 以 `stownbyindex` 定义数组第 0 项。对象配置是
  元素调用的实参。原实现能恢复配置的字段，并在异常流上线性合并数组成员，
  但遇到跨分支的完整元素时，数组的私有构造缺少保留值投影，先报
  `kProjection / kLiteralStagedStorage`。O0/O2 下，普通 `try`、构造后的
  `await` 和在元素内 `await` 的对照均复现同一诊断，普通无异常流对照已完整。
- 共用的 [LiteralPlan](../../../src/source/literal_plan.cc) 验证数组自有索引、
  连续下标和完成前的身份隔离。[保留数组提交](../../../src/source/logical_evaluation.cc)
  在普通和 Before/Commit/Catch 流中复用这份证明。分阶段流使用已有支配树确认
  每次较早写入在最后定义前成功提交，数组在终点生成。较早元素的求值仍为原址
  保留值，最终元素仍使用已有的求值树。重定较早元素的调用树根后，独立的
  [组合校验](../../../src/source/phase_composition.cc) 重建事件与 catch 作用域，
  [可见使用索引](../../../src/source/module_evaluation.cc) 统一决定临时绑定。
  Commit 索引一次构建，每个定义和选中元素只消费一次，受影响的组合根排序。
- 同一机制通过 [O0/O2 行为对照](../../../tests/integration/phased_retained_arrays.mjs)
  的 8 种写法、712 组比较，含连续调用、提前求值的对象元素、可选等待、
  元素内等待、循环重建和嵌套 catch。覆盖属性读顺序、callee 替换、receiver、
  闭包、异步拒绝、异常截断、数组身份与自有描述符。继承索引 setter 是
  `Set` 与自有定义的语义反例。既有原生测试继续覆盖超前观察、遗漏定义、错误
  索引和 200/201 边界。已确认仍开放的邻近场景是带可能抛出语义的 `createarraywithbuffer`
  分配，以及捕获快照条件下另一个调用引用拒绝，见 `extended-probes.log`。
- SDK 编译的跨等待数组在 1/200/201/400 个元素时完整，800 个元素进入打印阶段
  后由结构校验的内存限制拒绝，证据在 `scaling/800/replay/manifest.json`。
  没有扩大预算或改动超时阈值。
- 提前启用末尾提交的候选曾使第 1,342 条 `Network` 回退，其前部嵌套字面量的
  临时原因与可见使用数不符。最终构建统一读已有的使用索引，并先让原谓词路径及
  扩展选择路径尝试已支持的原生字面量。`Network` 的源码和两份位置表逐字节一致。
- 原记录完整导出 44,249 字节，通过 Node 语法检查。`getMixData` 的待机、发布、
  异常与身份轨迹通过 144 组指令模型对照。定向 CTest 15/15。额外选取的
  `object_buffer_test` 有原有测试接口编译错误，生产代码和本轮回归构建通过。
  最终复扫前 3,200 条，3,184 条完整、6 条拒绝、1 条部分恢复、9 条仅结构。
  只有第 3,136 条改变状态，原有 9,549 份完整产物和 3 份部分产物均逐字节一致。
  各段最高进程 RSS 为 234,504,192 字节。证据位于
  `build/review/fortune-mix-discover-next/`，含 `replay-prefix/comparison.json`。
  整应用 Ark 与全量验收仍暂停。

- 下一条第 3,149 条 `FHServiceViewTabItemView` 的方法 6301319 在 PC 345
  `callthisrange`（六个实参）仍缺早期读取的调用引用。引用取于 PC 8，实参包含
  带短路可选访问的对象配置和链式构建。O0/O2 对照在简化链式后缀后仍复现，
  简化对象字段或预先求值对象则完整。原始指令和初始用例见
  `build/review/fortune-service-view-tab-next/`。

### 第 3,149 条 FHServiceViewTabItemView 的短路字段和调用引用（2026-11-23）

- 方法 6301319 在 PC 8 读取原方法属性，在 PC 345 使用原接收者调用。
  对象实参的 `badgeStatus && (第一比较 || 第二比较)` 有三条原始结果边；
  第二比较在可选链汇合后求值。原先用末端比较的操作树验证整个分支，
  该树不含已经独立证明的可选链事件，内层候选因此被丢弃。无导入的 O0/O2
  样例复现同一问题，预先求值实参或简化字段的对照完整。
- [分支覆盖索引](../../../src/source/selection_arm_coverage.cc) 对实际控制前缀
  接续块复用同一个支配树事件普查。`path` 保留前缀的原 phi 与精确消费点，
  末端求值树单独提供接续区间的覆盖，外层区间再证实原效果顺序和调用引用。
  同时，[选择归属索引](../../../src/source/logical_evaluation.cc) 的候选视图
  沿[模块读与 guard 的精确配对](../../../src/source/module_evaluation.cc)连接到
  同一谓词根。原记录在只修接续区间时仍拒绝，导入版回归也复现这个缺口。
  纯谓词的检查保留不变。接续查询为常数时间，归属索引继续使用线性记忆化。
- [O0/O2 行为回归](../../../tests/integration/logical_reference_ownership.mjs)
  加入了普通字段、带模块绑定及链式后缀的字段、计算读取和反向混合短路，
  共 22,560 组对照，其中新增 3,600 组。覆盖 getter、coercion、真假值、callee
  被替换、原接收者和异常先后。独立导出的 28 个单因素写法均完整。
  额外的普通实参、数组、循环体和闭包写法也完整。带显式异常/恢复作用域的对照、
  计算字段定义以及四路和五路层叠短路仍有拒绝。已定位四路用例在较早的
  测试并保留值的 phi 上缺少原始使用对应，独立于本轮已修复的末端区间。
- 第 3,149 条完整导出 29,774 字节并通过 Node 语法检查。实际 `builder`
  的 1,224 组指令模型对照覆盖三条结果边、调用前的替换、模块属性访问、
  对象和 `Map` 实参的顺序与抛错。定向 CTest 9/12，三个拒绝在 `484e08aa`
  重链基线上同一断言复现，分别为 `logical_regions_test:767`、
  `phase_reference_test:191`、`logical_reference_routes_test:93`。
- 前 3,200 条复扫为 3,185 条完整、5 条拒绝、1 条部分恢复、9 条仅结构。
  仅第 3,149 条改变状态，原有 9,552 份完整产物和 3 份部分产物逐字节一致。
  分段进程峰值 RSS 最大 238,436,352 字节。证据位于
  `build/review/fortune-service-view-tab-next/`，含 `suffix-red.log`、
  `guard-red.log`、`oracle.log`、`verified-prefix/comparison.json` 和
  `baseline-checks.log`。整应用 Ark 与全量验收仍暂停。
- 下一条第 3,178 条 `AntTaskPoolDefinition` 的方法 6330065 在 PC 69
  用 `newobjapply` 构造对象。目标来自 PC 32 的模块对象成员读取，拒绝为
  `CallPlanError::kConstructorIdentity`。现有构造证明只接受已证明直接函数
  对象身份的值。原始指令见 `build/review/ant-task-pool-definition-next/`。

## 扩展构造调用的宿主分派（2026-11-23，Codex）

- 第 3,178 条的首个未证义务是 `newobjapply` 与源码 `new` 的构造分派等价性，
  私有实参数组已经通过所有权证明。固定版 Ark 在 Proxy 路径可以先访问
  construct trap，普通 `new` 对不可构造目标在访问前抛错。模块名也不能
  证明构造器身份，因为原生模块读取全局加载入口。扩展既有宿主能力接口，
  原语接收保存的构造器与原私有数组，保留索引读取、顺序和异常。普通已证明
  构造器仍打印原生 `new`。详见 [object-creators.md](object-creators.md)。
- 在明确提供 `construct_apply` 的 API 导出中，第 3,178 条完整，源码
  5,147 字节并通过 Node 语法检查。清单记录宿主绑定。用模拟 taskpool 和
  宿主原语执行 6 个记录级场景，验证 rest 转发、属性顺序、`new.target`、
  Proxy 分派模型和异常。Ark 原语的实际运行尚未验收。默认 CLI 未提供该原语，
  该条仍拒绝，诊断从仅有方法定位细化为 6330065 / PC 69。
- 真实 O0/O2 编译的模块成员、解构别名、参数、条件合流、闭包、await 和循环
  内 try/catch 共 14 个同原因案例均用相同能力完整导出。直接类和无 spread 的
  成员构造共 4 个对照产物逐字节一致。单测验证参数提前/延后、异常、两种 cache
  宽度、共享数组拒绝、语法篡改和名称冲突。定向 CTest 共 8 项通过，包含 4,642
  个 Node 构造对照。另一个 `call_spread_source_test` 在旧导出二进制
  `many-exits-structure` 也复现同一条第 103 行断言。
- 默认 CLI 复扫前 3,200 条，3,185 完整、5 拒绝、1 部分恢复、9 仅结构。
  9,555 份完整制品与 3 份部分制品逐字节一致。仅第 3,178、3,195 条补充
  构造指令定位。分段进程峰值 RSS 最大 237,142,016 字节。
  证据位于 `build/review/ant-task-pool-definition-next/`，包括
  `host-target/manifest.json`、`default-final/manifest.json`、
  `hosted-record-oracle.log`、`hosted-identity-probes.log`、
  `hosted-shapes.log`、`final-checks.log` 和 `verified-prefix/comparison.json`。
  默认导出需要精确宿主原语或可证明的构造分派等价性。全量和 Ark 验收仍暂停。

## 第 3,178 条的桌面 Ark 复编译与执行（2026-11-23，Codex）

- 正式 `abc_structure --value-source --host-construct-apply NAME` 将已声明的
  原语传给原有记录导出接口，清单记录实际依赖。无此参数的构造分派门禁保持
  原样。本地 DevEco Previewer 的 Ark VM 运行同一 realm 的引导函数，用
  `lda` 和 `newobjapply` 直接传递数组。O0/O2 均验证索引 getter、忽略
  `Symbol.iterator`、Proxy trap 的输入与顺序、`new.target`、抛错和宿主
  绑定的不可改写性。普通范围构造在相同的非可构造 Proxy 反例中先抛 TypeError。
- 真实导出原先在 `as "AntTask"` 处被动态 Ark 前端拒绝。原因是普通输出对
  所有公开名使用字符串，而宿主源码需能复用 Ark 的标识符语法。使用宿主原语的
  模块对可表示名称用已有 `IdentifierName` 分类写出，任意字符串名称保留精确
  转义。导出单测覆盖两类名称，CLI 回归用真实 O0 和默认优化的构造展开输入检查
  原语依赖、普通导出拒绝和无效绑定名。
- 正式 CLI 导出的第 3,178 条直接用 es2abc O0/O2 复编译，两个制品在桌面 Ark VM
  各通过 5 个行为场景。依赖模块通过测试加载器提供模拟 `taskpool`，覆盖空与非空
  rest、Proxy 分派、构造器异常和属性 getter 异常。原记录导出文件未经过文本改写。
  定向 CTest 共 9 项通过。本次验证没有设备、实装 `taskpool` 或整应用验收。
- 默认前 3,200 条复扫与上一轮一致，3,185 完整、5 拒绝、1 部分和 9 仅结构，
  9,555 份完整制品和 3 份部分制品逐字节一致。证据位于
  `build/review/ant-task-pool-ark/` 的 `cli-host-target/manifest.json`、
  `record-cli-O{0,2}.log`、`adapter-oracle-O{0,2}.log`、`runtime-identities.txt`、
  `cli-checks.log` 与 `verified-prefix/comparison.json`。
- 另外在试验源码中用内联 `new taskpool.Task(first, ...rest)` 替换原语调用，
  O0/O2 均重新生成 `newobjapply` 并通过相同的桌面行为场景。该无宿主路径
  尚未接入引擎。需由实际参数展开、原效果与对应 Ark 前端共同证明，尤其要
  区分内联实参和已经提前建好的数组。全量验收仍暂停。

## 默认输出保留 Ark 构造分派（2026-11-23，Codex）

- 默认记录导出按证据选择构造语法并标明制品要求。现有直接构造器保持普通
  `new`。未知构造器仅在实际私有展开数组为同一调用的内联实参、原始展开步骤
  和求值/异常顺序可证时，使用 Ark 动态前端会编回 `newobjapply` 的写法，
  通过现有 `.ets` 路径发布。移除面向普通用户的 `--host-construct-apply`，
  显式原语仍由嵌入接口提供。真实展开事实来自已验证的数组构造计划，无新增图扫描。
- 第 3,178 条 `AntTaskPoolDefinition.ets` 默认完整导出 5,111 字节。
  第 3,195 条 `TaskPoolDefinitions.ets` 同样由默认路径恢复。两个原样输出均经
  es2abc O0/O2 复编译并检查 `newobjapply`，在桌面 Ark VM 各通过 5 个和 3 个
  记录级行为场景。测试加载器提供模拟 `taskpool`，覆盖参数转发、普通构造、
  Proxy trap 和异常。无设备或整应用验收。
- 通用性复验覆盖 14 个 O0/O2 同因案例，包括直接参数、模块成员与解构、条件
  合流、闭包、await 和循环内 catch，均通过默认导出及 O0/O2 复编译。4 个原先
  可用的对照制品逐字节一致。单测覆盖无实际展开、共享及外部数组和伪造展开事实。
  定向 CTest 11 项通过，构造 CLI 与前端往返套件通过。
- 前 3,200 条为 3,187 完整、3 拒绝、1 部分、9 仅结构。只新增上述两条，
  既有 9,555 份完整制品和 3 份部分制品逐字节一致。分段进程峰值 RSS 最大
  236,584,960 字节。报告位于 `build/review/ant-task-pool-native/`，
  含 `default-target/manifest.json`、`record-O{0,2}.log`、
  `task-pool-O{0,2}.log`、`shapes.log`、`construct-roundtrip.log`、
  `final-checks.log` 和 `verified-prefix/comparison.json`。
  按顺序下一条为第 3,181 条 `ApplicationManager`，方法 6332815 首个失败
  为数组实参共享证明。全量验收仍暂停。

### 默认 CLI 构造展开复验

- CTest 将构造展开和规模两项测试绑定到本次构建的 `abc_structure`。源码回归
  只传 `--value-source`，直接覆盖默认选择。`build/fast` 构建成功，4 项定向
  CTest 通过。此前失败的两个输入调用的是 `build/regression` 中的旧二进制。
- 使用新构建的 CLI 默认导出第 3,178 和 3,195 条。两条均完整生成 `.ets`，
  制品清单无宿主原语依赖，源码与此前通过桌面 Ark VM 验证的制品逐字节一致。
  两条源码均通过 es2abc O0/O2 复编译并确认生成 `newobjapply`。
  新证据位于 `build/review/construct-default-final.1tvjd8n5/`。

## 普通内层数组参与展开构造（2026-11-23，Codex）

1. **共同根因。** 第 3,181 条方法 6332815 在 PC 1352 创建外层数组，PC 1392
   创建普通内层数组，PC 1398 起写入内层数组。PC 1433 展开该数组时，原证明把
   内层 own write 当作独立观察，报 `kSharedOperand`。真实 O0/O2 编译的普通
   调用，以及带闭包和 catch 的 async 调用，均复现同一原因。
2. **相邻情形。** 14 个原拒绝的编译样例覆盖内层元素、缓冲前缀、混合深度、
   通过 eager 调用传递、内层 await、闭包和 catch。两个提前构造的对照源码
   逐字节一致。16 个 O0/O2 产物共通过 400 个 Node 源语言对照，核对实参、getter、
   接收者和任意抛出值。该对照沿用已有数组展开契约。
3. **复用条件。** 内层 fresh allocation 是外层构造的唯一晚求值输入，其元素
   定义与占用沿用原验证。其他用法仍是观察，反例保留真正共享的内层数组。
   回归交替组合普通和展开数组，覆盖逐操作拆块与 200/201/400/800 层。
4. **统一机制。** 原实参队列通过一次索引纳入内层自身的定义。排序、cursor
   方程、全路径事件和 catch 校验共同处理内外层。独立 verifier 重建同一
   归属。普通独立数组走原有计划，无逐层重查全图。

- `ApplicationManager` 从拒绝转为带类型化缺口的部分源码，31,200 字节，
  API 18 下用 es2abc O0/O2 编译通过。仅缺方法 6333801。默认路径在 PC 183
  报 `CloseEntryError::kAdvanceIdentity`，归入既有的可变迭代器取步问题。
  试验性地提供现有三个精确宿主绑定后，越过该门禁，又遇到 PC 473 的内部值
  合流和后续树流拒绝。该试验未新增 CLI 选项，当前记录仍为部分恢复。
- 前 3,200 条复扫确认 3,187 完整、2 拒绝、2 部分、9 仅结构。第 3,189 条
  越过相同的共享误判，仍有独立 `kOperand`。9,561 份完整制品及此前 3 份
  部分制品逐字节一致。分段进程峰值 RSS 最大 241,827,840 字节。10 项定向
  CTest 通过。证据见 `build/review/application-manager-next/` 下的
  `baseline.log`、`fixed-target/manifest.json`、`host-target/manifest.json`、
  `shapes.log`、`array-mixed-unit.log`、`ctest.log` 和
  `verified-prefix/comparison.json`。全量与设备验收仍待完成。

## 显式迭代中的接收者求值归属（2026-11-23，Codex）

- 第 3,181 条方法 6333801 的 guarded catch payload 证明通过后，属性读取
  与后续 PC 488 的显式调用共用一个接收者表达式，构树校验拒绝。求值阶段
  把显式接收者计为属性引用的一部分。实参在分支中求值时，调用阶段可能需要
  保留已读取的 callee 并显式传入原接收者，两处语法因此需要独立的读取节点。
- 已证迭代器取步可变且嵌入目标具备原语时，随方法的控制计划选定显式
  操作，从求值阶段起保留接收者用法。原有索引、可用性、相位与效果校验
  处理两处用法，需要时保存一次接收者供两处读取。调用阶段仍可选择通过
  引用证明的原生成员调用。每次求值构建和独立验证共享同一个用法判定，
  无新增图扫描。合成 fixture 覆盖跨 getter 和后续调用的已求值接收者。
- 同根真实编译样例新增 11 个可导出的 O0/O2 产物，覆盖条件实参、模块绑定、
  catch 内循环、嵌套处理器、switch 合流及寄存器范围实参。200/201/400/800
  个实参的 O0/O2 产物均可导出。普通实参和 O0 await 对照仍可导出。O2
  await 对照仍有打印拒绝，O2 循环对照仍有异常区域拒绝，捕获 catch 局部值
  的闭包在作用域更新阶段拒绝。四组源码的 O0/O2 产物与 SDK 反汇编回放
  对比通过 216 个场景，核对 getter、接收者、Proxy trap、实参副作用和原抛出值。
- `ApplicationManager.ets` 用现有嵌入 API 全部导出，共 38,212 字节，
  清单列出 iterator acquisition、object check 和 receiver call 原语。原样
  输出通过 es2abc API 18 的 O0/O2 复编译。默认 CLI 的 6333801 仍报
  `kAdvanceIdentity`。取步槽可以被关闭方法改写，默认源码还需表达这项
  行为。整记录 Ark 行为和设备验收尚未验证。
  证据见 `build/review/application-manager-close/` 的 `structure-parent.log`、
  `forest-detail.log`、`shapes-{before,after,extra,scale}.log`、`receiver-behavior.log`、
  `host-final-target/manifest.json`、`host-final-performance.log` 及
  `host-fixed-api18-O{0,2}.abc`。12 项定向 CTest 通过，见 `final-checks.log`。
- 默认前 3,200 条复扫为 3,187 完整、2 拒绝、2 部分、9 仅结构。9,561 份
  完整制品与 6 份部分制品逐字节一致，分段进程峰值 RSS 最大
  238,108,672 字节。证据见 `final-prefix/comparison.json`。全量验收待完成。

## 混合迭代器取步的完整输入来源（2026-11-23，Codex）

- 原取步分析能证明 `.next` 和 `.return` 都可能到达同一个 callee。新验证
  检查整个 copy/phi 输入闭包。只有所有活输入都来自同一个迭代器的 `.next`
  或已有保护区域候选的 `.return` 读取，才记录完整来源。第三方参数、字面量
  和无已知来源的输入都会使完整来源待证。构建和独立验证共享有界 SSA 工作队列，
  每个值的状态只能增加常数次，整方法只有一次新增入边普查。
- `big.abc` 的 `ApplicationManager` 方法 6333801 在原 PC 183、工作 PC 174
  通过完整 callee 来源验证。O0/O2 真实编译 fixture 验证合法合流与 2/3 个
  兄弟迭代器。将已有继续路径接入参数或 `undefined` 后，两种优化级别均拒绝
  该来源结论，独立验证也拒绝改写证明。去掉全输入检查时复验可以捕捉误判。
- 同一迭代器含 2、3、200、201 个正常关闭出口的八个 O0/O2 产物均通过来源
  重验。输入、清单和探针制品位于同目录的 `transfers-*`。
- 默认源码仍保留 6333801 的缺口。取步值域现已闭合，Ark `for…of` 复编译还需
  证明关闭状态写入、正常完成和抛出路径以及 catch 后的重新取步逐边对应。
  定向 CTest 10 项通过。证据见 `build/review/application-manager-native/`
  的 `origins.log`、`regression.log` 与 `final-checks.log`。
- 默认前 3,200 条复扫确认 3,187 完整、2 拒绝、2 部分、9 仅结构。9,567
  份源码及定位制品逐字节一致。分段进程峰值 RSS 最大 238,010,368 字节，
  见 `prefix/comparison.json`。全量和设备验收待完成。

## 关闭方法重新取步与用户保护区（2026-11-23，Codex）

- `ApplicationManager` 方法 6333801 的两份关闭代码原 PC 分别为 369、556。
  原验证把第一份 `.return` 值读入下一次取步当成普通逃逸，已关闭分支使合法
  `break` 的出口归属失败。原生 JavaScript 检查也要求用户 `try` 包围整个
  循环，覆盖不到 Ark 把内联关闭放在循环内用户 `catch` 的保护区这一情况。
- 原始边界分析跟随纯复制的 Commit 传播关闭定义，区分 `.return` 成功读取
  与其他私有值。只有来源已闭合的取步 callee 可以消费这个关闭值。仍核查
  其他读取、接收者和作用域。已关闭分支的原始退出必须保留 pending action。
  用户 `try` 保留其 handler，原始触发入口及所有需保护事件均需落入该保护区。
  这些检查沿用现有稀疏边界分析，独立验证复算证据。
- 实际方法的两个边界均通过本地验证，证据覆盖 8 个入口和 41 条出口关系。
  受控探针沿原生树路径继续检查，已到达迭代器身份阶段。该阶段仍只接受
  实际 callee 等于初始 `.next`，在原 PC 170 报拒绝。正式 CLI 仍为部分恢复，
  待证明 Ark 复编译时每轮保存的 callee 和关闭状态保持对应。
- 10 项定向 CTest 通过。O0/O2 字节码回放新增 getter 或 `.return` 调用抛出后
  用户 handler 再抛出的场景，验证外层不会二次关闭。继续路径引入外部值时
  取步证据仍拒绝。2/3 个关闭出口的四个 O0/O2 产物通过原始边界复验。
  证据见 `build/review/application-manager-resume/` 的 `details.log`、
  `after-ownership.log`、`after-native/manifest.json` 和 `enclosure-checks.log`。
- 同源手写回归 fixture 在桌面 Ark VM 执行 O0/O2 共 16 个场景，验证关闭后取步
  的方法选择、`catch` 的异常对象身份、再次 `break` 或 `return` 的完成值。
  证据见 `runtime-reentry.log`。嵌入式 `ApplicationManager` 输出与前一版已
  复编译制品逐字节一致。
- 最终默认首 3,200 条复扫为 3,187 完整、2 拒绝、2 部分、9 仅结构。9,567
  份源码与定位制品逐字节一致。分段进程峰值 RSS 最大 230,080,512 字节，见
  `final-prefix/comparison.json`。全量与设备验收待完成。

## 混合取步的实际调用与原始边（2026-11-23，Codex）

- 身份索引分别记录初始 `.next` 与实际取步 callee。对同一迭代器的合流，逆向
  跟踪真实 copy 和 phi 输入，检查每个 `.return` 来源的私有状态与调用位点。
  用途普查向前跟踪关闭区内部的传递和合流，仍检查所有末端用途。随后沿原始
  物理边独立证明各来源实际在正常 Commit 到达，并为同一调用保存多个来源。
  混合 callee 的归属追加线性扫描。动态验证使用已有有界工作队列。
  迭代绑定检查复用同一份已验证的 SSA canonical 索引。
- O0/O2 内层 catch 下的 return、break、continue、嵌套 handler 和同方法
  2/3 个迭代器的回归通过。删除关闭读取证据后
  动态引用校验拒绝，插入外部参数或 `undefined` 后来源校验拒绝。同一迭代器
  含 2、3、200、201 个正常关闭出口的八个 O0/O2 制品通过。10 项定向 CTest
  通过，见 `build/review/application-manager-identity/` 下的
  `reuse-ctest.log` 和 `scale.log`。同一循环中两个并列 catch 通过本地探针。
  内层迭代器跨出自身继续外层循环时，O0 在关闭入口推导拒绝，O2 在异常计划
  阶段拒绝，尚未进入本次身份验证。见 `scenarios.log`。
- 单独的诊断制品让真实方法 6333801 与 O0/O2 内层 catch 样例经过正式的身份、
  动态引用与求值验证。统一出错点位于树中的原生 `for…of` 重验。它假定取步
  始终使用初始 `.next`。仅在诊断中对照真实 callee 后，三者均暴露下一项
  差异，即正常 `break` 或 `return` 触发的关闭 getter 异常应进入循环内的
  用户 catch，投影却接到循环外。见 `*-grounded.log` 与 `*-tree-route.log`。
  使用最终构建重验真实方法，见 `big-reuse-route.log`。
  需将关闭异常和待完成动作按原始出口验证，并检查 Ark 复编译跨迭代的关闭
  状态。默认路径仍将 6333801 标为缺口。
- 前 3,200 条复扫为 3,187 完整、2 拒绝、2 部分和 9 仅结构。完整与部分制品
  共 9,567 份逐字节一致。分段进程峰值 RSS 最大 233,062,400 字节，见
  `reuse-prefix/comparison.json` 及同目录进程日志。全量与设备验收待完成。

## 重新取步的最新写入与 Ark 闭环验证（2026-11-23，Codex）

- 动态引用证明现在检查每条原始边上的最近方法写入。混合取步的逆向工作队列
  遇到同一迭代器任何 `.return` 读取的正常 Commit 时，核对当前 callee
  是否就是该次读取的已证结果。未到 Commit 的 getter 异常保留旧方法。
  一次索引覆盖同一方法的所有关闭读取。
- 在具有两个并列用户 catch 的 O0/O2 产物中，将一个取步合流的来源改为
  已过期的 `.next`，同时保留另一关闭读取。静态身份重验通过，旧动态校验
  接受此变异，新校验定位到实际写入并拒绝。2/3/200/201 个关闭出口的正常
  O0/O2 制品通过，10 项定向 CTest 通过。证据见
  `build/review/application-manager-ark-flow/` 的 `stale-mutation.log`、
  `scale.log` 与 `final-ctest.log`。
- 诊断原型让实际记录和 O0/O2 内层 catch fixture 出具完整草稿。实际记录
  `ApplicationManager.ets` 原样经 SDK O0/O2 复编译。保留两个 fixture 的
  原样方法体并将导出名改用 Ark 标识符语法，各自用 O0/O2 复编译后，共通过
  40 项 SDK 字节码行为回放。真实草稿中 `installAppAndFindAppDesc` 的原样方法
  在模拟依赖下用桌面 Ark VM 运行，两种优化级别共通过 12 个场景，覆盖 await
  拒绝、关闭 getter 或调用失败后重新取步、再次跳过关闭及结果身份。
  证据见 `roundtrip.log`、`replay.log` 和 `ark-runtime-O{0,2}.log`。
- 树流试验按语法异常上下文区分循环内用户 catch 和循环外步进异常。
  诊断接受原边上已验证的 guard-bypass 结果，三个制品的源码与原草稿逐字节一致。
  诊断目前按同一循环和完成类型匹配候选关闭目标，正式校验需要从原始关闭入口
  绑定到具体源语句，并在目标流中表示 guard-bypass。实际 `break` 的来源
  为 `TryOrigin`，应复用出口复制
  规划中穿过 try-exit 节点的缓存解析。见 `origins-big.log`、`model-*.log`、
  `guard-*/manifest.json`。正式 CLI 继续标记该方法缺口。
- 前 3,200 条为 3,187 完整、2 拒绝、2 部分、9 仅结构。9,567 份制品逐字节
  一致，分段进程峰值 RSS 最大 230,899,712 字节。见
  `final-prefix/comparison.json` 及同目录进程日志。全量和设备验收待完成。

## 默认 Ark 导出的关闭状态与源语句归属（2026-11-23，Codex）

- 默认路径验证混合取步的完整方法来源和关闭状态。按实际 phi 入边跟踪
  closed 值，核对最近一次关闭写入。重新置为 false 必须回到新获取边界。
  优化器省去真实写入时，后续可达 guard 仍须观察已关闭状态。
- 出口复制规划与树校验共用控制转移解析。原始关闭入口穿过 try-exit 节点
  找到具体源语句，关闭异常对照该语句所在 catch。目标树流验证无副作用的
  guard-bypass 保留 pending action。目标语法标记为 ArkTS，CLI 自动选择。
- 迭代值验证通过已证明的受保护入口归属终止路径上的嵌套 try。原关闭区内
  的透明复制和物理 phi 可以将本轮 key 还给用户 catch，沿用同一份身份、作用域
  和边验证。O0/O2 的内层 return、break、continue、嵌套和并列 catch 均完整导出。
  四种单循环形状的原样导出各用 O0/O2 复编译和行为回放。外部 callee、过期
  `.next` 和删除已验证的关闭转移均被拒绝。2/3/200/201 个关闭出口的八个
  制品通过原始边复验。多个兄弟迭代器的四个制品通过原始证明，正式路径仍在
  多出口控制阶段部分恢复。带标签的跨层 continue 仍在较早的异常或关闭入口
  阶段拒绝。11 项定向 CTest 通过。
- `ApplicationManager.ets` 和 `AlogUtil.ets` 由默认 CLI 完整导出，分别为
  31,986 与 14,262 字节，均原样通过 SDK O0/O2 复编译。实际恢复的
  `installAppAndFindAppDesc` 和 `getFileName` 在模拟依赖下分别通过桌面 Ark
  O0/O2 共 12 个场景。证据见 `build/review/application-manager-exact/` 下的
  `real-roundtrip.log`、`alog-runtime-O{0,2}.log`、`final-ctest.log`、
  `scale.log` 和 `siblings.log`。异步方法与前轮执行的草稿逐字节一致。
- 首 3,200 条复扫为 3,189 完整、2 拒绝、9 仅结构。两条旧部分记录转为完整，
  其余 9,561 份完整制品逐字节一致，分段进程峰值 RSS 最大 228,163,584 字节。
  见 `published-prefix/comparison.json`。按顺序下一条为第 3,189 条
  `MicroApplicationContext` 的方法 6340086，首个证明缺口为数组实参。
  全量及整应用设备验收待完成。

## 展开数组中的条件合流与调用归属（2026-11-23，Codex）

- 第 3,189 条 `MicroApplicationContext` 的方法 6340086 在 PC 574 创建内层
  数组并写入前三个元素。最后一个元素来自直接沿用的参数或 PC 619 构造的
  默认值，经 PC 625 读取、PC 627 写入。PC 641 消费该数组的迭代器，PC 652
  使用外层私有实参数组发起调用。原字节码的抛出边均保留。当前第一个拒绝为
  `ArrayInitializationError::kOperand`。
- 同因复现分别使用 `[base, ...[0, item, value ?? fallback()]]`、
  `[base, ...[...items, value ?? fallback()]]`、
  `[base, value ?? fallback(), ...items]`，以及 `try` 中将第一种内层数组展开
  为异步方法实参。SDK API 12 的 O0/O2 共八个独立制品均复现该拒绝。
  提前求出选择值并保存完整密集数组的两个对照可完整导出，24 个 Node 行为
  对照全部通过。脚本、编译指令和 manifest 位于
  `build/review/micro-application-context/`。
- 禁止发布的诊断构建用于定位后续依赖。仅跳过 late phi 与直线效果检查时，
  phase corridor 会从不同路径的本地效果坐标相减。跳过该检查后，实际记录和
  两个异步实参样例继续在 `CallSpreadError::kOrder` 拒绝。三个非调用样例的
  六个诊断导出虽然标记完整，但均把合流值替换为 `undefined`，部分还将迭代
  提前到默认分支之前。Node 对照逐制品发现 10/12、10/12、12/12 个差异。
  证据见 `individual-shapes.log`、`selection-oracle.log` 和 `selection.log`。
- 恢复需要让同一份条件归属证明消费最后一次写入的原始 `UseId`，用原始边封闭
  选择前后效果，并把封闭区间作为外层展开和调用的操作数。已有密集 own-index
  暂存可承接私有且无可观察效果的前缀。已执行的 spread、可能抛出的读取、调用
  Reference 和异常快照需要保持原顺序。必须逐层验证数组身份、迭代器调用次数和
  实参归属，包含先展开后合流的反例。本轮未修改发布路径或核计新增完整记录。

## 恢复展开数组中的选择值（2026-11-23，Codex）

- 数组规划用原始 `UseId` 登记分阶段图中的晚到选择值。已有条件证明拥有
  选择、保留值和实际复制。数组剩余的存储、cursor、逃逸与直线效果证明
  保持生效。公共求值组合从最后一个事件反向复验数组和嵌套子树的全部
  原始事件，并在属于该数组的实参用点跨越已证明的选择合流。每个展开及
  分支抛出点使用原异常派发和快照。独立数组表达式与调用实参共用此验证。
- 树生成按依赖等待分支与内层数组的语法节点，只组装一次。原数组分配及
  消费点仍决定源码执行位置。直接元素、展开源、展开后的元素、三个相邻
  选择及分开的两层构造均走该路径。临时数组的身份与 `Symbol.iterator`
  调用保持可观察。没有依据样本、寄存器、指令位置或选择数量分流。
- 实编译的七种形态在 O0/O2 下完整导出，通过 1,092 个运行对照。200、201、
  400 项的 O0/O2 和 800 项的 O2 再验证惰性与顺序。800 项 O0 仍触发方法
  资源上限；await 位于选择臂、部分嵌套选择及普通流中有序前缀的诊断样例
  仍有覆盖缺口。额外配对检查的六个旧失败在改动前的同版本诊断二进制复现。
  11 项定向 CTest 通过，见 `build/review/micro-application-context/`。
- `MicroApplicationContext.ets` 默认完整导出 36,101 字节，整份原样源码通过
  SDK API 12 beta3 的 O0/O2 复编译。`startApp` 原样方法体用模拟依赖在
  桌面 Ark 各通过 10 个场景，覆盖 fallback 新实例、非空实参身份、getter、
  调用、await 抛错和先行拦截。整包及设备验收待完成。
- 前 3,200 条为 3,190 完整、1 拒绝、9 仅结构，新增 `MicroApplicationContext`，
  既有 9,567 份完整制品逐字节一致。分段进程峰值 RSS 最大为 237,551,616
  字节。方法 6340086 的单次完整求值与树构建样本为 10.64 毫秒墙钟时间。
  见 `final-prefix/comparison.json`、`final-performance.log` 和
  `published-roundtrip.log`。按顺序继续第 3,192 条 `NavigationHelper`，方法
  6344108 / PC 611 的成员调用未取得原 callee 的引用归属。

## 字面量实参的已验证词法检查事件（2026-11-23，Codex）

- 第 3,192 条 `NavigationHelper.navigateTo` 在 PC 524 取得成员引用，第一
  个字面量实参在 PC 543 读取捕获绑定、PC 547 检查 TDZ，PC 563 完成。
  第二个字面量实参含选择值，PC 611 调用。原引用组合只使用字面量结构视图，
  并单独补记模块 guard。它在第一实参反向验证时遇到已经配对的词法检查，
  却找不到其字面量归属。复用包含模块及词法检查的共同事件视图，两个原始
  事件继续按读、检查、getter、调用的顺序验证，原异常边和 before-throw
  快照约束继续生效。
- 九种实编译形态覆盖普通、可选与 computed 调用、嵌套字段、三个实参、
  await 后调用、直接捕获值、构造器和多次捕获读取。O0/O2 共 18 个制品，
  1,442 个 Node 对照覆盖初始化前后的回调、异常身份、getter、改写方法和
  空接收者。新增回归在改动前复现拒绝，11 项定向 CTest 通过。第二实参的
  选择臂内再执行带检查的捕获读取、以及部分混合对象展开仍是独立覆盖缺口。
- 默认 CLI 完整导出 16,326 字节，通过 Node 语法检查。SDK O0/O2 整份
  复编译只将公开导出别名的标识符转写为 SDK 接受的语法。`navigateTo` 的
  原样方法体在模拟依赖下通过 24 个桌面 Ark VM 场景。整应用和设备验收待完成。
- 前 3,200 条为 3,191 完整、9 仅结构，既有 9,570 份完整制品逐字节一致，
  分段进程峰值 RSS 最大 241,172,480 字节。第 3,201 至 3,400 条另行扫描，
  190 完整、10 拒绝。按顺序下一个拒绝是第 3,218 条 `AppMarketUtil`，
  方法 6358874 在 PC 437 的异常边产生未归属的表达式。证据见
  `build/review/navigation-helper/`。

## 复核构造展开的 CLI 默认行为（2026-11-23，Codex）

- 当前构建的 CLI 已移除旧宿主选项。仅用 `--value-source` 开启源码导出，
  `AntTaskPoolDefinition` 和 `TaskPoolDefinitions` 均完整导出为 `.ets`，
  清单无需宿主原语。两份产物分别经 es2abc O0/O2 复编译，均生成
  `newobjapply`。构造单测、源码集成和前端往返 3 项 CTest 通过。

## 第 3,218 条的迭代器异常快照（2026-11-23，Codex）

- `AppMarketUtil.canStartAppByModeBlack` 方法 6358874 的外层 catch 需要保留
  各条抛出边的原值。PC 437 和 PC 441 出自隐藏的关闭区，在当前可达的限定
  转移中均可抵达该 catch。第一段循环重抛的值与入循环时的 `true` 同源。
  第二段循环的 PC 474 读取 `next` 时仍使用先前的快照，PC 483 则从循环合流
  取得当前值，PC 487 及后续迭代步骤使用更新后的快照。PC 718 的重抛还会
  进入另一条受保护的关闭路径。删除原复制或将所有快照提升到第一次取迭代器
  会改变 catch 的可观察值。
- 实编译的变化值、常量更新、调用后更新与 continue 路径复现缺少原始异常边
  源码落点。独立试验为 O2 常量更新样例从成功 Commit 生成暂存计划；原始图
  校验通过，源码流校验发现一个暂存定义无法支配隐式 next 事件，正确拒绝导出。
  关闭前后和普通循环回边需要共同的存储证明。候选位置来自普通可见定义、原始
  phi 来边以及已有的关闭入口。用同一批到达定义查询核对每个要求快照的 Before
  点，同时核对限定关闭转移的最终处理器与原异常值。原始图和源码流须分别成立。
- 树验证直接借用求值计划的同一份不可变结果暂存方案时只索引和验证一次；独立
  输入仍复验并与计划对应。单测核对索引结果一致、借用方案工作量降低，保留独立
  输入篡改拒绝。6 项定向 CTest 通过，包括 952 次原生迭代暂存行为对照；变化值
  样例当前验证拒绝边的位置。实际记录复跑仍在 PC 437 / 边 410 拒绝。本轮证据
  位于 `build/review/app-market-util/` 的 `context.log`、`ports.log`、
  `normal-dominance.log`、`final-ctest.log` 与 `verified.eSCnVx/out/manifest.json`。

## 将限定关闭路径的快照接回源码（2026-11-23，Codex）

- 从已验证的关闭转移反推外层 catch 所需的值。沿原始边应用一次并行复制的
  逆向代换，穿过已证明可隐藏的处理器，在保留的 catch 停止。只有同一物理边
  的所有可达关闭状态都有源码入口时，才移除该边上的原暂存。普通与限定关闭路径
  共用源值、可用性和归属检查。每条物理边的 phi 搜索索引建一次，已有迭代身份
  能满足分析时直接借用。
- 取迭代器及缓存 `next` 属性在同一次进入循环时执行，快照相同时共用已验证的
  入口暂存。循环步进继续要求相应迭代的值。同类 O0/O2 样例中，更新绑定、常量、
  调用后更新与 continue 的首个拒绝都从属性读取推进到 `next()` 调用。
- 192 个 O0/O2 制品覆盖 return、break、continue、throw、透明及可观察的处理器，
  以及分支、嵌套和相邻循环。其中四个原拒绝制品完整恢复。两种新增的正向回归核对
  同一快照槽在相邻循环中的不同值、关闭 getter 和调用的异常、原异常身份及执行
  顺序。借用 Node 验证重新生成的源码，转发异常套件共 2,528 次对照。15 项定向
  CTest 通过。改动前的构建复现两种新断言的失败。
- 第 3,218 条 `AppMarketUtil` 的首个拒绝从 PC 437 / 边 410 推进到 PC 487 / 边
  457。PC 483 的原复制读取循环头 phi。边 451 提供首次值，边 534 提供回边值，
  后者来自另一份有两个输入的合流。接下来需要在首次进入及所有回边上证明隐式
  `next()` 之前的赋值，独立核对原异常边进入 catch 时看到的值。
- 前 3,400 条复扫为 3,381 完整、10 拒绝、9 仅结构。既有 10,143 份完整产物
  和位置表逐字节一致，单进程峰值 RSS 最大为 236,208,128 字节。证据位于
  `build/review/app-market-util/` 的 `qualified-shapes.json`、`next-snapshot.log`、
  `retained-qualified-ctest.log` 与 `qualified-retained-*/comparison.json`。

## 恢复循环回边上的异常快照（2026-11-23，Codex）

- 同一迭代中，隐式 next、对象检查、done 与 value 的异常要求都读取已保留的
  循环头 phi。逐条证明首次来边的取值与已有入口暂存一致，回边在原有并行复制
  成功后保存当前值。保留每条原抛出边和对应处理器，独立源码流校验实际暂存定义
  是否到达各隐式事件。关闭暂存与步进暂存共享值可用性和支配分析。
- 两次暂存即使读取同一个 SSA 标识，也可能读到不同迭代的值。新增按现有活跃
  事实构建的支配分析，每次写入或作用域重置都从新入口开始。对同一私有绑定，只有
  先前读点支配后来的读点且暂存提交次序成立时，才能复用该值。单测覆盖重新经过
  读点的回边、绕过该读点的回边、两次读取之间的写入及 200、201、400、800 点扩展。
- 18 项定向 CTest 通过。迭代快照套件对 O0/O2 输出执行 1,976 次行为对照，
  覆盖用元素和常量更新、调用后更新、多个 continue 和两个独立快照槽。旧构建
  在可变回边样例的首次 next 拒绝，当前要求完整源码与行为结果一致。
- 第 3,218 条的 `canStartAppByModeBlack`（6358874）通过记录级管线验证。记录
  仍在另一方法 6358323 的 PC 95 / 边 70 失败。原始字节码的 PC 79 取得 `for…in`
  枚举器，失败经 PC 95 重抛至外层 catch。PC 97 更新快照寄存器，PC 99 取下一键。
  两类实现需要共同验证转发边和步进边的存储。五种有更新的 `for…in` 样例在
  O0/O2 复现，稳定值对照的两个制品均完整导出。证据见
  `build/review/app-market-util/` 的 `step-final-ctest.log`、`step-native-multi.log`、
  `step-final-3201-3400/comparison.json`、`for-in-instructions.jsonl` 与
  `enumeration-shapes.log`。
- 前 3,400 条复扫为 3,381 完整、10 拒绝、9 仅结构。原有 10,143 份源码和
  位置表逐字节一致。分段复扫的单进程峰值 RSS 最大为 235,274,240 字节。
  前 3,200 条对照见 `build/review/app-market-util/step-final-prefix/comparison.json`。

## 恢复属性枚举的异常快照（2026-11-23，Codex）

- 第 3,218 条 `AppMarketUtil` 方法 6358323 的枚举初始化经透明处理器转发异常。
  树构建在原始 Before 入口保存最终 catch 要读的值。每条入口都核对局部值
  可用性，每条转发出口核对相同的暂存需求。实际取键沿用 `for…of` 的首次
  来边和回边证明，独立源码流以同一批到达定义查询核对两个协议的隐式抛出。
- 枚举的结束比较以已证明的键值和 `undefined` 为输入，排除泛型 `eq` 的保守
  异常边。相邻两循环的 O2 对照还发现，取键之前的复制在打印为循环体语句时
  丢失空枚举的赋值。利用期望下一事件的索引、原始定义支配和循环头 phi
  证明同一次激活的读值，源码在耗尽时也读取正确的当前值。
- 14 种源码形态的 28 个 O0/O2 制品通过 2,016 次 Node 行为对照，覆盖两次
  枚举共享 catch、嵌套、分支、多路 continue、break、透明和可观察的重抛、
  finally、闭包、多个槽和空输入。一个动态循环后接不改值的第二个循环，
  当前仍在第二个取键处拒绝，需扩展隐式事件对不变暂存的覆盖关系。
- `AppMarketUtil` 默认完整导出 50,918 字节并通过语法检查，方法 6358323
  的定向样本约 6.7 毫秒，原样方法在模拟依赖下通过 8 个 Node 冒烟场景。
  17 项定向 CTest 通过。证据见 `build/review/app-market-util/enumeration-timed.xG3OSv/`、
  `enumeration-final-ctest.log` 和 `enumeration-extra.awn17pzk/`。
- 前 3,400 条复扫为 3,382 完整、9 拒绝、9 仅结构。仅第 3,218 条新增，
  原有 10,143 份源码与位置表逐字节一致，分段进程峰值 RSS 最大为 240,713,728
  字节。见 `enumeration-sealed-prefix/comparison.json`。按顺序下一条是第 3,258 条
  `Code128Writer`（6373423），方法 6373702 的捕获变量生命周期检查拒绝未访问的
  合成 `RegionControl` 1570。诊断见 `build/review/code128-writer.scJTFn/cell-control.log`。
  全包和设备验收待完成。

## 原生异常关闭入口的标签归属（2026-11-23，Codex）

- 第 3,258 条 `Code128Writer.encodeCode`（6373702）在前向控制布局中有 11 个
  由原始异常边触发的迭代器关闭入口。它们没有普通源码来边。旧布局为这些入口
  建立合成标签，作用域验证随后要求遍历这些标签。构建与独立校验共用已有的
  标签省略清单，以原始异常边和已证实的待完成异常识别入口。关闭单元及其
  原始结果、异常传播和捕获生命周期继续独立验证。
- API 12/18、O0/O2 的 36 个制品通过 12,672 次 Node 行为对照，覆盖共享
  switch 后续接、单双及嵌套循环、闭包、内外 catch、continue、break、return，
  以及迭代异常与关闭 getter 或调用抛错的优先级。旧二进制复现新回归的拒绝。
  17 项定向 CTest 通过。带闭包的 break/return 另有环境更新证明缺口，
  部分 finally 组合仍在关闭证明阶段拒绝。证据见 `build/review/code128-writer.scJTFn/`。
- `Code128Writer` 完整导出 24,803 字节并通过语法检查。替换导入依赖后，
  原样类体通过 7 项 Node 冒烟检查。方法的定向耗时样本约 41 毫秒。
- 前 3,400 条为 3,383 完整、8 拒绝、9 仅结构。仅新增第 3,258 条，既有
  10,146 份源码与位置表逐字节一致，分段峰值 RSS 最大 236,879,872 字节。
  见 `prefix/comparison.json`。顺序下一条为第 3,263 条 `UPCEANReader`，
  方法 6375475 的派生构造器协议报错，原始 PC 43 为零参数 `supercallthisrange`。
  原始图属于普通 range 路径，失败发生在构造器接收者 guard 的值等价证明。
  局部捕获帧在 PC 49 读取绑定并在 PC 51 执行 guard。诊断见
  `build/review/upcean-reader.0x8ODd/guard.log`。

## 循环中派生构造器的词法接收者（2026-11-23，Codex）

- 第 3,263 条 `UPCEANReader`（6375226）方法 6375475 的旧词法槽值分析要求整个
  正常 CFG 无环。虽然环境在循环外分配，PC 51 的 guard 仍得不到 PC 49 的
  到达值。家族读取复用正常输入的循环证据，从显式 super 协议的实际操作数
  沿 SSA 复制及合流追到已解析的本地词法槽。需要完整生命周期时，在构建正常
  工作图前交给已有的分阶段接收者证明。实际读取、成功 Commit、异常边和闭包
  写入仍由分阶段验证负责。查询只为整个方法遍历一次相关 SSA 图。
- O0/O2 的 26 个制品中，10 个原拒绝制品完整导出，覆盖 super 前循环、后置
  for/while、嵌套循环及分支 super 合流，Node 对照通过。10 个既有完整制品
  逐字节一致，包括异常构造、寄存器接收者、无环捕获、捕获无关槽和隐式转发。
  循环中的 spread 已进入树构建，后续仍在词法生命周期检查拒绝。super 前调用
  捕获接收者的闭包仍在子函数表达式证明拒绝，可能重复 super 的反例仍拒绝。
  需要独立提升实例字段的构造器保留现有字段路径。新增 O0/O2 固定回归在旧构建
  均失败，在当前构建通过 60 次 Node 对照。另有 9 项定向 CTest 通过。
- `UPCEANReader` 完整导出 2,524 字节。原样源码在模拟导入下验证了父构造器
  抛错、派生类接收者、模式表、校验和与解码委派。前 3,400 条复扫为 3,384
  完整、7 拒绝、9 仅结构。仅新增第 3,263 条，既有 10,149 份源码和位置表
  逐字节一致，分段进程峰值 RSS 最大 235,405,312 字节。证据见
  `build/review/upcean-reader.0x8ODd/` 的 `final-out/manifest.json`、
  `prefix/comparison.json`、`variants-{before,after}.json` 及 `record-oracle.mjs`。
- 顺序下一条为第 3,294 条 `encoder`（6392917）。闭包在方法 6393242 的 PC 32
  创建，所捕获词法槽在 PC 61 提交初始化。子方法 6393213 的 PC 157 读取该槽，
  PC 161 执行 Hole guard。当前父作用域验证在初始化前的创建点拒绝这条捕获。
  复现见 `build/review/encoder.fWvxZ3/`。全包和设备验收待完成。

## TDZ 检查后的合流来边（2026-11-23，Codex）

- 第 3,294 条 `encoder` 的捕获读取（6393213，PC 157）与 PC 161 的 guard
  已匹配。原检查把来自 guard 成功 Commit 的混合 phi 输入视为未经检查的
  使用，随后将捕获需求加强到 Language。共用的 `ProveGuardedReads` 现在在
  各输入所属的来边核对 Commit 支配。普通路径与之后的异常路径使用同一条件，
  其他分支可以携带不同的值。guard 失败前读到的值不能出现在 catch 暂存中。
  查询复用既有支配索引，保持每条使用一次遍历。作用域、声明位置和异常状态
  继续由现有层验证。
- 六种源码形态的 12 个旧拒绝 O0/O2 制品完整恢复，Node 差分验证了分支、
  空值回退、多个前驱、循环回边、异常合流及 finally 的值和日志。两个恒等
  捕获对照产物逐字节一致。新增固定 O0/O2 回归区分 guard 失败时的旧值与
  成功后再抛错时的新值，且可检出提前声明与删掉检查的变异。分析单测包含
  guard 失败边与后续抛出边的混合合流反例。9 项定向 CTest 通过。
- `encoder` 完整导出 6,995 字节并通过语法检查，原样源码在模拟依赖下验证
  默认和显式 hints、QR 与线性条码、失败记录以及快速路径返回身份。前 3,400 条
  复扫为 3,385 完整、6 拒绝、9 仅结构。仅新增 `encoder`，既有 10,152 份源码和
  位置表逐字节一致，分段进程峰值 RSS 最大 239,140,864 字节。证据见
  `build/review/encoder.fWvxZ3/` 的 `edge.log`、`shape-results.json`、
  `phi-out/manifest.json`、`encoder-oracle.mjs` 和 `prefix/comparison.json`。
- 顺序下一条为第 3,343 条 `GroupResultFeedViewModel`（6452377）。
  `logDominateExposure`（6453677）在求值计划的归属检查失败，复现见
  `build/review/group-result-feed.y3C40e/`。全包和设备验收待完成。

## 按原始来边复验构造选择（2026-11-23，Codex）

- 第 3,343 条 `GroupResultFeedViewModel.logDominateExposure`（6453677）在 PC 219
  的一个分支建立了构造表达式归属。求值计划完成后，同一分支也可以走普通选择
  识别路径，旧校验重建时因此丢失已登记的构造臂。计划现在保留每个构造臂的
  原始入口边与 phi 使用。独立校验按该边重建和核对 phi 输入，仍复验完整路径的
  归属和效果，不用最终布局重新选择已登记臂的表示。未登记的臂沿用普通发现。
- API 12 beta3/18、O0/O2 的 40 个同因制品完整恢复。4,320 次 Node 对照覆盖
  普通与惰性导入、分支倒置、嵌套空值回退、多重选择、数组与对象构造、
  getter、调用接收者和抛错顺序。44 个完整对照制品逐字节一致，另有 spread、
  try 和赋值场景保留独立的成员引用拒绝。固定回归在旧二进制复现；单测拒绝
  篡改来边、phi 使用、分支或覆盖证书。6 项定向 CTest 通过，
  `logical_regions_test:767` 在当前和历史基线都失败。
- 第 3,343、3,344、3,362 条完整导出，分别为 `GroupResultFeedViewModel`、
  `GroupResultMoreViewModel`、`ResultFeedViewModel`。三份原样 `.ets` 均通过
  Ark 前端 O0/O2 复编译。每个导出方法在模拟导入下通过 192 次独立模型对照。
  Node 按普通导入运行对照，Ark 惰性模块加载时机仍待实际运行验证。
- 前 3,400 条复扫为 3,388 完整、3 拒绝、9 仅结构，既有 10,155 份源码及
  位置表逐字节一致。分段进程峰值 RSS 最大 241,139,712 字节。
  证据在 `build/review/group-result-feed.y3C40e/` 的 `published.log`、
  `import-oracles.json`、`records-oracle.mjs` 和 `prefix/comparison.json`。
- 顺序下一条是第 3,352 条 `ResultFeedContentView`（6462654）。方法 6462952
  的 PC 1149 为范围成员调用，分阶段引用组合在操作 451 的 `kScope` 检查拒绝。
  复现见 `build/review/result-feed-content.M3uQ43/`。全包和设备验收待完成。

## 构造展开 CLI 迁移提示（2026-11-23，Codex）

- `--value-source` 沿用按构造调用证明自动选择的默认行为。旧命令中的
  `--host-construct-apply NAME` 在读取输入前收到结构化迁移提示，提示删除参数和
  绑定名。行为说明见 [object-creators.md](object-creators.md)。
- 构建及 7 项定向 CTest 通过。当前 CLI 默认导出的 `AntTaskPoolDefinition.ets`
  和 `TaskPoolDefinitions.ets` 与此前桌面 Ark 验证的版本逐字节一致，清单均无
  宿主绑定依赖。两份原样输出通过固定 es2abc O0/O2 复编译并生成 `newobjapply`。
  证据见 `build/review/construct-default-cli.mf9wh2ek/`。

## 较早模块实参的 TDZ 与求值顺序（2026-11-23，Codex）

- 第 3,352 条 `ResultFeedContentView` 在方法 6462952 的 PC 1027 读取模块值，
  PC 1032 执行 TDZ 检查。读取是 PC 1149 成员调用的第二个源码实参，早于条件
  实参。选择规划曾把 guard 用点和调用用点都计作源码值的使用，导致读取落入
  后面条件的前缀。现在较早模块实参查询既有 `PhaseCorridors::UniqueUse`，它
  只吸收经模块配对证明的 guard 依赖。前缀仍逐一检查读取、guard 的异常派发和
  参数从左到右的原始顺序。验证器用同一规则重建生产者和实际调用 UseId。
  普通调用目标的使用统计保持原有范围。没有新增全图索引或逐实参图扫描。
- API 12 beta3/18 和 O0/O2 共测 64 个制品，24 个同因 O2 制品完整恢复，6 个
  已完整制品逐字节一致。此前拒绝的 34 个制品仍有独立的前缀或表示义务。
  30 个完整制品通过 3,240 组 Node 对照，覆盖普通与惰性导入、多个较早实参、
  多个选择、短路、循环、箭头闭包、`async`、`finally` 和多引用对照。两份
  `finally` 输入的清理调用按实际字节码异常边对照。新增固定普通和惰性导入
  回归均可在旧二进制复现，覆盖 live binding 更新与抛错顺序。12 项定向 CTest
  通过 11 项，`phase_reference_test:191` 的断言在已有基线也失败。
- `ResultFeedContentView` 和第 3,361 条 `ResultFeedContentViewModel` 原样
  `.ets` 分别为 48,255 和 82,021 字节，均通过固定 es2abc O0/O2 复编译。
  模拟模块依赖下对两份导出执行 200 组行为对照。Node 对照将惰性导入适配为
  普通导入，实际 Ark 惰性加载仍待运行验证。
- 前 3,400 条复扫为 3,390 完整、1 拒绝、9 仅结构。既有 10,164 份源码和位置
  表逐字节一致，分段进程峰值 RSS 最大 230,129,664 字节。证据见
  `build/review/result-feed-content.M3uQ43/` 的 `prefix-v2/comparison.json`、
  `shapes-before-after-v2.json`、`shapes-oracle.log` 和 `final-out-v2/manifest.json`。
  全包和设备验收待完成。
- 顺序下一条为第 3,393 条 `CustomBaseViewModel`（6524860）。方法 6525357
  的 PC 1977 复制在 `for…of` 投影上已到达本轮取值之后，但其 SSA 结果尚未
  获得该轮实际迭代值证明。复现定位见 `build/review/custom-base-view-model.nsC6S2/`。

## 穿过嵌套迭代器关闭的外层值（2026-11-23，Codex）

- 第 3,393 条 `CustomBaseViewModel.reloadData`（6525357）在 PC 1977 使用外层
  `for…of` 的当前值。一个 phi 来自普通路径，另一个经过内层迭代器的关闭与
  异常入口。旧证明只能传递投影保留阶段或同一迭代器关闭内部的值。现在，对已
  验证并折叠的关闭和透明转发阶段，按原始可达前驱证明外层已取值状态。每条
  原始 phi 输入仍独立验证，关闭内部的物理复制不会登记成新的源码绑定。
- 两类路径复用同一份前驱索引，接收者身份回溯也消费该索引。稀疏查询对每个
  迭代器与阶段配对缓存结果，沿原边传播不成立的入口状态，包含循环中的合流。
  原有关闭动作归属、处理器优先级与投影后循环状态验证继续生效。
- 48 份 O0/O2 制品中，8 份原拒绝制品完整恢复，原有 20 份完整源码逐字节
  一致。覆盖内层提前退出、正常耗尽、外层重复取值、透明异常转发、闭包及不同
  寄存器分配。带外部标签退出和相邻 `while` 的其他现有拒绝仍可复现。两个
  固定 O2 样例在修改前均拒绝，O0/O2 合计通过 240 组 Node 对照，含关闭 getter、
  调用与异常、外层值身份和求值顺序。23 项定向 CTest 通过 20 项。其余三项在
  同一基线重链接后亦失败于 `for_of_iteration_test:207` 或 `protocol_topology_test:118`。
- 真实导出 `CustomBaseViewModel.ets` 为 6,184 字节，原样通过 es2abc O0/O2
  复编译，在模拟依赖下通过 300 组 Node 对照。方法墙钟为 115.90 毫秒。
  同机交错三次采样，`EntryAbility` 3510287 的墙钟中位数为 102.16 → 98.88
  毫秒，线程 CPU 中位数为 100.40 → 98.87 毫秒。
- 前 3,400 条为 3,391 完整、9 仅结构，既有 10,170 份源码和位置表逐字节一致。
  分段最高 RSS 为 230,719,488 字节。后续 200 条为 194 完整、6 拒绝。顺序
  下一条为第 3,441 条 `APGFrontHistoryView`（6564348），方法 6566459 遇到
  `ExceptionControlError::kCrossEntry`。全包和设备验收待完成。证据见
  `build/review/custom-base-view-model.nsC6S2/` 的 `prefix/comparison.json`、
  `next-3600/manifest.json`、`perf-comparison.json` 和 `record-oracle.log`。

## 循环条件前缀与接收者检查（2026-11-23，Codex）

- 第 3,441 条 `APGFrontHistoryView.setTopWithModelCallBack`（6566459）两个判断
  共用一段后续代码，其中一路先执行一个循环。循环投影的退出弧只是循环完成摘要。
  控制节点现在区分线性前缀、保留语句的区域前缀和独立控制边界。循环可以留在
  区域前缀内，也可作为其入口。验证器沿实际已核对的边计算包装入口个数，循环
  回边继续按原始 `continue` 对应进入循环体。正反例覆盖直接入口、带前导动作和
  把循环区域错误标成线性前缀。
- 同一记录的构造器闭包在成员调用前缀和透明异常转发处各遇到已证明初始化的
  接收者检查。前后实参规划复用接收者检查的类型与输入证明。操作数验证把这份
  证明发布到原始流，恢复和异常暂存从同一事实识别不可能的异常完成。原始 guard
  位置，以及读取属性、调用和进入 handler 的可达边，仍由各自验证器核对。
- 对照矩阵覆盖 40 份直接循环入口恢复、4 份接收者实参恢复和 28 份透明转发恢复，
  含 API 12 beta3/18、O0/O2、`while`、`for`、`do…while`、提前 `break`、带
  控制分支和闭包的前缀、`async` 及外层 `catch`。80 份既有循环对照的源码逐字节
  一致。新增固定制品分别复现三个拒绝点，现通过 376 组 Node 行为对照。11 项定向
  CTest 通过。
- `APGFrontHistoryView.ets` 完整导出 26,745 字节，原样通过 es2abc O0/O2
  复编译。模拟依赖下验证了置顶阈值、异常关闭、清除记录、回调接收者、参数和
  方案派发，共 336 组对照。前 3,600 条为 3,586 完整、5 拒绝、9 仅结构。
  既有 10,755 份完整源码和位置表逐字节一致，分段进程最高 RSS 为 234,717,184
  字节。全包和设备验收待完成。证据见 `build/review/apg-front-history-view.WUpZqX/`
  的 `final-prefix/comparison.json`、`final-out/manifest.json`、`record-oracle.log`。
- 顺序下一条第 3,518 条 `@alipay/hometab/Index.ets`（6646525）的 11 个惰性
  间接导出都可匹配原来的本地导入。导入写出层在请求 0 拒绝该组合，独立编译的
  `import lazy` 后接 `export { local }` 也触发同一诊断。证据见
  `build/review/hometab-module-index.p7SBVB/`。

## 惰性导入绑定的间接导出（2026-11-23，Codex）

- 第 3,518 条 `@alipay/hometab/Index.ets`（6646525）完整导出 5,205 字节。
  模块写出器按请求 ID 和解码后的导入名查找既有惰性导入槽，通过本地槽
  对应的 `export { local as name }` 保留活动绑定。固定 Ark 前端原样
  O0/O2 复编译后，请求顺序和阶段、全部导入与导出表一致。普通再导出
  和星号再导出沿用各自语法。
- 6 项定向 CTest 通过。新增 O0/O2 固定制品覆盖同名异请求、同槽多别名、
  默认导入以及惰性与普通再导出混合。基线拒绝两份制品，修复后 Ark 原样
  复编译的模块表和阶段一致。改写临时 ABC 中默认导入的请求后，仍拒绝
  用不同请求上的同名导入完成再导出。Node 对照只验证适配为普通导入后的
  活动绑定，未验证 Ark VM 惰性初始化时机。200/201/400/800 个导入和再导出
  的规模输入全部恢复，单次进程峰值 RSS 为 10,092,544 至 11,091,968 字节。
- 前 3,600 条为 3,587 完整、4 拒绝、9 仅结构。只新增第 3,518 条，已有
  10,758 份源码和位置表逐字节一致，分段进程最高 RSS 228,376,576 字节。
  顺序下一条第 3,556 条 `PageCollectorMgr`（6679733）的首次拒绝位于方法
  6680119 / PC 144。求值图把计算键分配给定义操作的准确用点，字面量验证
  仍要求键在分配前可用。证据见 `build/review/hometab-module-index.p7SBVB/`
  的 `prefix/comparison.json`、`module-diff-O{0,2}.json` 和
  `page-collector-bytecode.jsonl`。全包和设备验收待完成。

## 字面量计算键、右值和成员调用（2026-11-23，Codex）

- 第 3,556 条 `PageCollectorMgr`（6679733）完整导出 6,324 字节。方法
  6680119 的 PC 144 复用键的内联归属及顺序证明。PC 151 的成员调用用原生
  字面量的隐式接收者证明，计算定义和属性展开都按共同定义分类计数。调用前
  的 callee/receiver、较早实参与字面量依序由既有调度和校验重放。
- 方法 6680293 的 PC 210 用原始字符串键的转换证明保留带方法调用的右值。
  方法 6680496 的 PC 105 用字面量子树中无效果且不抛出的右值证明保留动态
  键。右值有用户调用且键可能调用转换钩子时，两个优化等级继续报 `kLiteralOrder`，
  现在提供原 RHS 的 UseId 和 ValueId。详见 [形状审计](shape-restrictions-audit.md)。
- 2 份固定制品通过 224 组 Node 源码对照，检查键 getter、原生转换、`__proto__`、
  符号、描述符、原异常、先取 callee、receiver 及共享对象。独立 O0/O2 样例
  确认计算定义及展开作为调用实参都由同一用点规则恢复。10 项定向 CTest 中
  8 项通过。`literal_plan_test:1139` 与 `literal_field_forests.mjs:54` 的
  两项断言在本轮初始版本也复现。
- 真记录原样通过 Ark 前端 O0/O2 复编译。适配惰性导入并模拟模块后，通过 25 组
  Node 行为检查，覆盖记录顺序、接收者、属性描述符、`toString` 抛错和代理派发。
  实际 Ark VM 惰性执行待验证。
- 前 3,600 条为 3,588 完整、3 拒绝、9 仅结构。10,761 份既有完整制品中，
  10,760 份逐字节一致。第 580 条 `html5parser/parse.mjs` 把独立的对象展开
  内联到原来的调用实参，两份位置表一致，旧版与新版通过 42 组输入、属性读取
  顺序和异常对照。分段进程最高 RSS 239,468,544 字节。证据见
  `build/review/hometab-module-index.p7SBVB/` 的 `literal-prefix-final/comparison.json`、
  `record-checks.log`、`page-collector-fourth/manifest.json`。全包和设备验收待完成。
- 顺序下一条第 3,557 条 `PageReporter`（6680612）在 6681342 / PC 454 拒绝。
  动态键经惰性模块读取和属性读取取得，PC 451 的右值调用先于定义操作内的键
  转换。当前两端都可能执行用户代码，需要独立保留 Ark 的键转换时机。复现见
  `page-reporter-bytecode.jsonl`。

## Ark 计算属性的键转换顺序（2026-11-23，Codex）

- 第 3,557 条 `PageReporter` 的方法 6681342 / PC 454 在右值调用成功后转换
  已经求得的动态键。字面量验证复用现有子树证明，在顺序可观察时记录原生 Ark
  延后转换。树验证逐项绑定原键、原右值和定义操作，转换回调和异常保留在该操作。
  模块发布自动选 `.ets`。需要保留的属性数不引入重复图遍历，标记每操作一字节。
- 按序验证第 3,557、3,559 和 3,564 条，`PageReporter`、`HCRPCMetricsV2`
  和 `LaunchCollectorMgr` 均完整导出。三份原样制品均通过 pinned es2abc
  API 12 beta3/18 O0/O2 复编译。三条分别保留 13、10、6 个计算字段定义。
- 独立的 API 12/18 O0/O2 输入在原路径均拒绝，现完整并自动标记 ArkTS。
  8 份原样复编译制品共通过 312 组桌面 Ark VM 行为检查，覆盖键和值的读取顺序、
  右值抛错阻止后续转换、转换抛错、异常身份、成员调用、描述符及重复键。两份
  标准固定制品接入 CTest。更广的样例覆盖嵌套对象、循环、闭包、类方法、任意
  调用、await、yield 和 spread。20 份变体中 17 份完整往返，O2 yield 与 O0/O2
  条件右值有独立的树恢复缺口。200/201/400/800 个计算定义均完整导出，单条耗时
  14–50 毫秒，进程峰值 RSS 最大 28,835,840 字节。
- 12 项定向 CTest 通过 10 项。`literal_plan_test:1139` 与
  `literal_field_forests.mjs:54` 仍为已复现的基线断言。前 3,600 条为
  3,591 完整、9 仅结构、0 拒绝。10,764 份既有源码与位置表逐字节一致。
  分段最高峰值 RSS 为 240,304,128 字节。接续 200 条为 193 完整、7 拒绝。
  证据见 `build/review/page-reporter-key.q206rs/` 的 `prefix/comparison.json`、
  `next-3800/manifest.json`、`rebuilt-*.log` 和 `ctest.log`。全包和实际应用设备
  验收待完成。
- 顺序下一条第 3,631 条 `HCConfigUtil`（6735010），方法 6735544 的 PC 218
  在成员调用前仍保留跨区域读取，诊断为 `CallReferenceError::kNotInline`。

## 检查型闭包读取完成后的条件实参（2026-11-23，Codex）

- 第 3,631 条 `HCConfigUtil`（6735010）完整导出 52,185 字节。方法 6735544
  的 PC 218 是外层成员调用。内层分支的检查型闭包读取和调用证明在首次条件
  发现后完成，因此外层合流曾缺少该臂。成功组合原始 phi 输入后，现在在同一
  回放中检查并接纳新成立的条件实参。若候选改变已发布的选择，复用相同区域
  只回放已发布选择，保留已成立的检查型调用。方法 6735631 的 PC 97 验证了
  这个情形。详见 [形状审计](shape-restrictions-audit.md)。
- 8 份原拒绝的 API18 O0/O2 例完整恢复，包含可选调用、单路和连续判定、
  await、try/catch 及闭包 TDZ。每份原样通过 API 12 beta3/18 O0/O2 复编译。
  另有 32 份已完整对照制品逐字节一致。独立回退矩阵中 4 份制品在仅启用发现时
  退回拒绝，回放保留后完整。两份固定 ABC 的 Node 差分覆盖 38 个新增场景。
- 真记录原样通过 API 12 beta3/18 O0/O2 复编译。适配惰性导入并模拟依赖后，
  `rollbackTimelyPush`、`rollbackTimelyPushValidTime`、`hcRefreshExperiment`
  通过 25 组行为检查，包含等待失败、被替换的成员、捕获及两级调用的异常。
  8 项定向 CTest 通过 6 项。`phase_reference_test:191` 和
  `selection_sequence_coverage_test:74` 在修改前重新链接也复现。
- 前 3,800 条为 3,785 完整、6 拒绝、9 仅结构。11,352 份既有制品中仅第 1,673
  条 `SwitchManager.mjs` 的条件前缀写法变化，旧新版通过 48 组顺序、参数、
  分支和异常对照。分段最高 RSS 236,437,504 字节。证据见
  `build/review/hc-config-util.xiAf2d/` 的 `prefix/comparison.json`、
  `real-oracle.log`、`switch-comparison.log`、`final-checks.log` 和
  `baseline-checks.log`。全包和设备验收待完成。
- 顺序下一条第 3,665 条 `HCFeedbackActionSheet`（6773074）。`aboutToAppear`
  方法 6774153 / PC 361 是带显式接收者和数组实参的 `apply`。成员读取未内联，
  复现见 `feedback-action-sheet-bytecode.jsonl`。

## 私有数组的实参归属（2026-11-23，Codex）

- 按序复查第 3,665 条 `HCFeedbackActionSheet`。普通值恢复已证明数组的私有
  初始化，并安全推迟空数组分配。选择分析找到了六条短路出口及正常出口形成的
  完整合流。原始成员 getter 在选择前执行。新实参索引复用数组初始化步骤，
  沿唯一外部消费把元素、展开源及嵌套操作数接到成员调用上。未获得构造证据、
  或有其他数组观察时，该归属不成立。
- 真记录在 6774153 / PC 361 仍为 `CallReferenceError::kNotInline`。独立的
  O0/O2 可选链展开复现同类拒绝。跟踪确认普通选择消费者把 `ValueArraySpread`
  的源当成不支持的协议角色。临时接入该操作数后，调用区间仍未覆盖数组构造。
  强制使用 phased 路径也不能通过原选择回放。下一步仍在本条，复用数组计划的
  真实语法操作数和事件区间，在同一证明中核对选择、迭代、getter、接收者与
  调用顺序。证据见 `build/review/feedback-action-sheet.02dBsZ/`。
- Release 重建 `abc_structure` 和 `abc_semantic`。数组归属的新增断言在旧
  头文件上失败，在当前实现通过。6 项定向 CTest 通过 5 项，
  `logical_reference_routes_test:93` 在旧头文件重新编译后同样失败，
  日志逐字节一致。
- 前 3,800 条复扫得到 3,785 完整、6 拒绝、9 仅结构。11,355 份已完成制品的
  源码及位置表逐字节一致。最大分段 RSS 为 237,879,296 字节。见同目录
  `prefix/comparison.json`。全包及设备验收待完成。

## 条件展开与普通成员引用（2026-11-23，Codex）

- 第 3,665 条 `HCFeedbackActionSheet`（6773074）完整导出 18,829 字节。普通
  选择把原始条件结果绑定到数组计划中的真实操作数。调用区间按顺序合并选择、
  私有构造步骤和调用，独立验证重放同一关系。反编译保留 `aboutToAppear` 中的
  getter、接收者、可选链和迭代，详见 [形状审计](shape-restrictions-audit.md)。
- 真记录原样通过 API 12 beta3 和 API 18 的 O0/O2 复编译。适配惰性导入并
  模拟依赖后，`aboutToAppear` 通过 208 组 Node 对照，覆盖 getter 与迭代异常、
  第二次读取变更、回调身份和配置分支。6 个独立 O0/O2 示例通过 672 组
  行为对照，旧版在首个示例的成员引用处失败。9 项定向 CTest 通过 8 项，
  `logical_reference_routes_test:93` 为已复现的基线失败。
- 前 3,800 条最终复扫为 3,786 完整、5 拒绝、9 仅结构。11,355 份既有源码和
  位置表逐字节一致。最大分段 RSS 为 235,257,856 字节。证据见
  `build/review/conditional-array-call.njXrUa/` 的 `final-prefix/comparison.json`、
  `real-oracle.log`、复编译日志和 `ctest.log`。全包和设备验收待完成。
- 顺序下一条第 3,684 条 `HCCubeProcessHandler`（6788793），`process` 方法
  6789214 的原始 PC 600 / 工作 PC 571 为 `callthis1`。它的实参来自原始 PC 592
  的 `newobjrange`。分相追踪显示构造器在合流前后的操作数桥接未能形成完整
  区间，外层成员引用因此保留。普通的条件构造器实参在五个 O0/O2 示例中已经
  能导出，下一步需要缩小到实际失效的跨合流操作数。证据见 `next-bytecode.jsonl`
  与 `next-construct.log`。

## 延后复制的条件实参（2026-11-23，Codex）

- 第 3,684 条 `HCCubeProcessHandler`（6788793）完整导出 5,507 字节。
  `process` 的 `newobjrange` 有两个条件实参。参数打包在两次分支已完成后
  才复制第一个结果，按复制位置回溯会先看到第二次合流。传递组合复用
  `phase_transports` 已验证的原实参使用和原合流，保留通用的效果顺序、
  执行次数和异常状态检查。
- 真记录原样通过 API 12 beta3、API 18 的 O0/O2 复编译。依赖桩下的
  `process` 通过 98 组 Node 对照。7 个 API 12/18 O0/O2 示例新增
  2,856 组行为对照，覆盖二到四个实参、计算成员、闭包、算术、await、
  抛错和 finally。桌面 Ark VM 对原始和复编译的抛错 finally 核对了
  三次清理调用和同一异常身份，4 种配置均一致。
- 8 项定向 CTest 通过 7 项，`phase_reference_test:191` 的输出与基线
  一致。前 3,800 条最终复扫为 3,787 完整、4 拒绝、9 仅结构，11,358 份
  已完整记录的源码与位置表逐字节一致。最大分段 RSS 231,686,144 字节。
  证据见 `build/review/hc-cube-process.STKsQJ/` 的 `final-prefix/comparison.json`、
  `real-oracle.log`、`finalizer-roundtrip.log` 和 `ctest.log`。整包及设备待验。
- 顺序下一条第 3,692 条 `HCTabDataManager`（6793171）。`fetchLatestData`
  方法 6794476 的原始 PC 806 / 工作 PC 763 为 `callthisrange`。分支 225
  的前缀操作 221 还被另一条 phi 输入 919 观察，作用域校验在该处拒绝
  内联。见同目录 `next-scope.log` 与 `next-bytecode.jsonl`。

## 顺序实参间的前缀读取（2026-11-23，Codex）

- 第 3,692 条 `HCTabDataManager`（6793171）完整导出 43,345 字节。
  `fetchLatestData` 调用的首个条件实参载入默认值，第三个条件实参的外层
  和嵌套分支分别从原始 phi 边读取同一值。此前作用域验证缺少对调用完成前、
  另一个已验证实参中的读取证明。原样源码通过 API 12 beta3、API 18
  的 O0/O2 复编译。该方法的非成功返回路线用依赖桩通过 184 组 Node
  行为对照，验证三次独立响应读取、getter 副作用、异常和原始接收者。
- 条件选择作用域按同一已验证消费操作的实参顺序、原始读取和正常合流的
  全路径支配证明值可用。嵌套分支继承所属实参，保留具体 phi 值和入边。
  条件内保存不能通过这条规则向其他实参发布。按需索引选择归属和入边，
  时间为 O(n log n)，空间为 O(n)，其中 n 为已验证归属与入边数。
  求值与重放共用这条规则，独立树验证仍检查实际保存、读取和异常顺序。
- 新增 16 个编译配置、1,728 组 Node 对照。共享有副作用的值、直接属性
  读取、嵌套调用使用 API 12/18 O0/O2，共享默认常量使用 O2。旧引擎在
  首个共享有副作用的样例拒绝。默认常量样例的 O0 仍在前缀事件处拒绝；
  条件支路内保存的反例仍不能由新规则放行。11 项定向 CTest 通过 10 项，
  `phase_reference_test:191` 与基线相同。
- 前 3,800 条最终复扫为 3,788 完整、3 拒绝、9 仅结构。11,361 份既有
  源码与位置表逐字节一致，最大分段 RSS 235,618,304 字节。证据见
  `build/review/hc-tab-data.Bee99z/` 的 `final-prefix/comparison.json`、
  `real-oracle.log`、`repro-final.log`、`ctest.log` 与 `extra-ctest.log`。
  全包和设备验收待完成。
- 顺序下一条为第 3,755 条 `Tracking100789Validator`（6829670）。
  方法 6831357 的 record 导出在原始 PC 1191 报
  `CompletionPortError::kTarget` 下的迭代资源拒绝，诊断另附原始 PC 4722。
  保留 64 MiB 方法资源边界，定位实际分配或稀疏状态约束后再处理。

## 迭代器方法缓存与重新进入（2026-11-23，Codex）

- 第 3,755 条 `Tracking100789Validator`（6829670）完整导出 65,046 字节。
  `generateComparisonTable`（6831357）包含 9 个迭代器协议。旧缓存分析为
  每个协议传播到整份投影控制图，在 3,189 节点图中触发稀疏状态上限。
  正反验证复用各自已建立的支配树和循环森林。通过成功 Commit 和最内共同
  自然循环检查新获取、缓存读取和步进；普通 try 分支与独立入口仍参与证明。
  新检查在线性索引上每个协议做 O(log L) 查询，L 为自然循环数。
  参见 [循环发现](loop-discovery.md#cached-iterator-method-across-re-entry)。
- 原样 ArkTS 通过 API 12 beta3、API 18 的 O0/O2 复编译。该方法用依赖桩
  通过 156 组 Node 对照，检查迭代器获取、`next` 读取与接收者、异常、
  关闭和报告内容。16 个编译配置新增 384 组对照，覆盖 24 个顺序迭代器、
  再获取、嵌套和普通异常处理。30 项定向 CTest 通过 29 项；
  `for_of_user_try_member_variants_test:207` 在旧迭代实现重链接后也失败。
- 16 层嵌套仍在 `GroundReferences` 的原始 SSA 接收者追溯访问限额处拒绝。
  这是原始操作数溯源中的资源约束。另一个内部 catch 承接 break 的独立示例在
  基线和本次均报 `CloseEntryError`。这两种场景仍需各自扩展覆盖。
- 前 3,800 条最终复扫为 3,789 完整、2 拒绝、9 仅结构。11,364 份既有
  源码与位置表逐字节一致，最大分段 RSS 232,472,576 字节。证据位于
  `build/review/tracking-activation.A0bV0q/` 的
  `final-prefix/comparison.json`、`real-oracle.log`、`ctest.log`、
  `member-baseline.log` 和 `nests-trace.log`。全包和设备验收待完成。
- 顺序下一条为第 3,779 条 `CustomCardComponent`（6842659）。方法
  `loadExternalModuleWidgets`（6845133）的原始 PC 107 / 工作 PC 96
  报 `TreeObligation::kForOfRecovery`。字节码和单条导出见同目录
  `next-bytecode.jsonl` 与 `next-record/manifest.json`。

## 动态导入的执行与异常边（2026-11-23，Codex）

- 第 3,779 条 `CustomCardComponent`（6842659）完整导出 43,602 字节。
  `loadExternalModuleWidgets`（6845133）的原始 PC 168 是 `dynamicimport`。
  源码已核对导入操作及其 specifier，但操作数验证缺少本征动作映射，树阶段
  无从核对导入失败应到达哪个迭代器关闭动作。统一动作映射发布该已验证表达式；
  操作数求值、导入动作及 `await` 的恢复仍保留各自的执行和异常边。
- 原样 ArkTS 通过 API 12 beta3、API 18 的 O0/O2 复编译。真实方法在依赖桩
  下通过 210 组 Node 对照，覆盖缓存、模块加载、构建器接收者和迭代器关闭。
  12 个配置新增 48 组对照，覆盖直接使用导入 Promise、保存后等待和直接等待，
  以及 specifier 转换、模块拒绝和调用方异常。第一个对照在基线复现拒绝。
  普通 await 调用和迭代器外的导入为通过的对照。13 项定向 CTest 均通过。
- 前 3,800 条最终复扫为 3,790 完整、1 拒绝、9 仅结构。唯一变化为本条恢复；
  11,367 份既有源码与位置表逐字节一致，最大分段 RSS 241,762,304 字节。
  证据位于 `build/review/custom-card-import.aSw1cn/` 的
  `final-prefix/comparison.json`、`ctest.log`、`real-oracle.log`
  和 `import-regression-baseline.log`。全包和设备验收待完成。
- 下一条为第 3,795 条 `ConfigUtils`（6860247），已通过记录树构建。
  方法 `static_initializer`（6860650）在记录打印阶段报
  `TreePrintError::kUnsupportedContext`。复查证据见同目录 `next-print.log`。

## 原生字段隐式接收者与词法存储（2026-11-23，Codex）

- 第 3,795 条 `ConfigUtils`（6860247）完整导出 4,742 字节。方法
  `static_initializer`（6860650）把接收者存入词法槽，再用于
  `convertBoolValue` 的原生字段定义。独立核对实际字段值闭包没有捕获该槽。
  字段接收者子树中的闭合本地存储进入已有定义求值、活跃性和异常检查。
  打印只沿已提交的公共表达式替换恢复同一所有者的 `this`，为省略的
  观察保留位置边界。直接接收者行为保持一致。实际捕获、受保护快照
  或未闭合的存储仍须保留，跨字段捕获的原生语法投影仍是独立缺口。
- 真实输出通过 Node 语法和 112 组行为对照，涵盖静态字段描述符、脱离
  类调用、热修复分派及配置访问。SDK 拒绝 `.mjs` 的带引号导出别名；
  五个别名均是合法标识符，仅规范化这五处引号后通过 API 12 beta3、API 18
  的 O0/O2 复编译。4 组实编译独立样例新增 8 组行为对照，
  覆盖有副作用的字段初始值、异常及描述符。旧引擎复现打印拒绝，
  真正捕获接收者的 O0/O2 反例仍守住发布边界。
- 21 项定向 CTest 中 16 项通过。原版重链接复现
  `binding_interference_test:385`、`class_initializer_file_test:395`，
  因此 `static_fields_source_test` 同样受第 395 行影响，
  `binding_interference_source_test` 因夹具失败未运行。
  `class_initializer_composition_source_test` 的诊断断言也在基线失败。
- 前 3,800 条最终复扫为 3,791 完整、9 仅结构，11,370 份既有源码及位置表
  逐字节一致，最大分段 RSS 229,277,696 字节。按重新读取的元数据实体顺序
  扩展到前 4,000 条后，为 3,989 完整、2 拒绝、9 仅结构。证据见
  `build/review/config-fields.I7UWrJ/` 的 `final-prefix/comparison.json`、
  `next-200/manifest.json`、`real-oracle.log` 和 `ctest.log`。
- 顺序下一条第 3,942 条 `LocationBridgeExtension`（7008521），方法
  7008927 的原始 PC 458 报 `CallReferenceError`。第 3,979 条
  `CacheProcessor`（7031719）仍拒绝。全包和设备验收待完成。

## 嵌套条件与词法初始化证明（2026-11-23，Codex）

- 第 3,942 条 `LocationBridgeExtension`（7008521）完整导出 35,759 字节，
  通过 Node 语法检查。方法 `onLocationResult`（7008927）的两个词法守卫
  都已有初始化证明。嵌套选值路径沿用平坦路径的公共证明和原始异常快照索引，
  允许三条入边共同形成成员调用的实参，并保留读取、调用和异常的执行顺序。
  每次查询仅访问既有索引。确实可能触发 TDZ 的读取和需要保存异常快照的操作
  仍受相应的证明约束。
- API 12/18 的 O0/O2 新增 640 组行为对照，覆盖 `let`、`const`、四层条件、
  多个汇聚入边和可变捕获，包括 getter、接收者、异常及序列化顺序。提前调用
  闭包的四种编译配置继续安全拒绝，源程序确实捕获 TDZ。基线复现第一个新增
  正例的成员调用拒绝。14 项定向 CTest 中 13 项通过，既有
  `phase_reference_test:191` 失败也在基线复现。
- 按记录顺序复扫前 4,000 条，3,990 完整、1 拒绝、9 仅结构。11,967 份
  既有源码及位置表逐字节一致，最大分段 RSS 为 234,553,344 字节。
  证据见 `build/review/location-selection.A46jtV/` 的 `real-final/manifest.json`、
  `final-prefix/comparison.json`、`ctest-final.log` 和 `captured-baseline.log`。
- 顺序下一条第 3,979 条 `CacheProcessor`（7031719），方法 7032041 的
  原始 PC 251 在条件路径报表达式放置失败。全包和设备验收待完成。

## 短路条件中的赋值根（2026-11-23，Codex）

- 第 3,979 条 `CacheProcessor`（7031719）完整导出 3,642 字节。
  `intercept`（7032041）在短路路径等待缓存查询，再写入接收者字段。
  指令没有 SSA 结果，但表达式森林已经建立赋值。短路序列表达式沿用
  已验证的根表达式，按原路径和异常阶段执行，并丢弃中间结果。
  `TreeFlow` 独立核对根表达式的身份、序列位置及异常快照。声明和控制转移
  仍由原有语句、完成和控制证明负责。此规则覆盖任意已降低为表达式的普通根，
  无需按属性写入指令、分支数或寄存器布局区分，也没有新增遍历。
- 新增具名和计算属性赋值，覆盖挂起、连续短路、跳过写入、键转换、setter
  接收者及异常。O0/O2 行为对照共 11,520 组，其中新增 2,816 组。
  基线复现表达式放置拒绝。17 项定向 CTest 通过 15 项，
  `decision_prefix_test:91` 和 `phased_decision_prefix_test:271`
  在基线重链接后同样失败。
- 真实输出通过 Node 语法检查和 1,512 组 `intercept` 行为对照，外部依赖
  由桩模块提供。SDK 拒绝带引号的导出别名，仅规范化 5 个标识符别名后
  通过 API 12 beta3、API 18 的 O0/O2 复编译。
- 前 4,000 条复扫为 3,991 完整、9 仅结构。11,970 份既有源码和位置表
  逐字节一致，最大分段 RSS 为 237,584,384 字节。扩展到前 4,200 条后，
  为 4,186 完整、5 拒绝、9 仅结构。下一条为第 4,076 条 `ResultData`
  （7106827），方法 7107731 的条件展开报 `ArrayInitializationError::kOperand`。
  证据见 `build/review/cache-processor.Eff2hn/` 的 `final-prefix/comparison.json`、
  `next-200/manifest.json`、`ctest-final.log`、`real-oracle.log` 和 `sdk.log`。
  全包和设备验收待完成。

## 普通流的私有数组前缀与晚合流展开（2026-11-23，Codex）

- 第 4,076 条 `ResultData`（7106827）的 `ArrayInitializationError::kOperand`
  已解除。方法 7107731 的两个展开输入都由分支汇聚后产生，其中第二个还经
  `map`。普通流复用已有数组位置证明，必要时延后新数组分配及其私有索引
  写入，缓冲数组采用固定 VM 的资源失败合同。前置参数、getter、闭包等
  存储值求值保持在原位置。证明使用活跃使用索引、原始合流可用性、支配和
  独立的 SSA 复核。保留复制、逃逸、循环重复和迭代副作用的边界。
- API 12/18 O0/O2 的新增普通流用例通过 960 组行为对照，覆盖缓冲前缀、
  前置 getter、多个前置元素、序列和 `map` 后继续展开。200/201/400/800
  的结构用例复核写入顺序及工作量增长，早期数组观察、复制和环路反例保持
  原位。另有 5 项固定编译专项通过。8 项定向 CTest 中 7 项通过，唯一失败
  的 `call_spread_source_test` 在基线同样失败于第 103 行。默认汇总的
  `isa_compiled_sources_test` 指向另一套构建目录，定向复验显式使用 `build/fast`。
- 前 4,200 条新复扫为 4,186 完整、5 拒绝、9 仅结构。12,558 份既有源码
  及位置表逐字节一致，最大分段 RSS 241,876,992 字节。
  唯一变化是 `ResultData` 的拒绝推进到原始 PC 151 的成员引用放置。
  普通流探针确认纯私有前缀记入引用事件时使直接展开失配。把私有事件与
  真实求值区分后，真实记录继续推进到 PC 257。带前置 getter 的成员调用
  还需要把该 getter 和嵌套 `map` 的选值接入同一引用区间，探针未发布。
  强制分相也仍拒绝。继续按序处理 `ResultData`。
- 证据见 `build/review/result-data.4kUKGQ/` 的 `tight-prefix/comparison.json`、
  `ctest-publish.log`、`compiled-targeted.log`、`api18.log`、
  `risk-tight/manifest.json` 和 `reference/trace.log`。全包和设备验收待完成。

## 展开实参组合中的成员引用（2026-11-23，Codex）

- 第 4,076 条 `ResultData`（7106827）已完整导出 11,855 字节。
  `mergeResultList`（7107731）的两个展开调用沿现有数组步骤及实际使用边
  归属前置 getter、保留的值和条件选值。内层 `flatMap` 的接收者与成员基值
  同属一次求值，只有在外层引用区间拥有其实际使用时才折叠重复传送。
  独立校验复查成员基值、接收者、实参区间及迭代顺序。
- 原始 `.ets` 源码通过本地 SDK 的 TypeScript 入口在 API 12 beta3 和 18
  的 O0/O2 复编译。使用桩依赖的真实方法对照通过 414 组，覆盖空值回退、
  `flatMap`、迭代异常、原接收者及实参期间替换方法。新增 480 组普通流对照
  通过 API 12，API 18 重跑同一矩阵也通过。更深的“多级可选链接空值回退”
  成员展开组合仍有独立覆盖缺口。
- 16 项定向 CTest 通过 13 项。三项失败均在基线复现，分别为
  `logical_reference_routes_test:93`、`logical_regions_test:767` 和
  `call_spread_source_test:103`。
- 前 4,200 条最终复扫为 4,187 完整、4 拒绝、9 仅结构。12,558 份既有源码
  和位置表逐字节一致，最大分段 RSS 为 231,784,448 字节。证据见
  `build/review/result-reference.wAbScy/` 的 `scoped-prefix/comparison.json`、
  `ctest-publish.log`、`unit-baseline/run.log`、`real-oracle.log` 和 `api18.log`。
- 下一条第 4,094 条 `DetailDataLoadManager`（7124704），方法
  `resetFirstPageData`（7125629）进入树结构校验后返回 `kUnsupportedSyntax`。
  全包和设备验收待完成。

## 同帧绑定和闭包捕获的 super 接收者（2026-11-24，Codex）

- 第 4,094 条 `DetailDataLoadManager`（7124704）已完整导出。
  `resetFirstPageData`（7125629）的 `super` 使用读取词法槽后的保留绑定。
  树结构和操作数校验共同标记需要身份验证的读，发布时复用跨函数接收者
  约束，额外核对本地读发生前已初始化。保留原始操作数、getter 与调用
  接收者、异常及求值顺序。打印优化保留被 `super` 语法吸收的接收者绑定。
- 8 项定向 CTest 通过。固定编译的 `lexical_super` 和 `super_captured_this`
  对照通过。本地 SDK 以 API 12 beta3 / 18 的 O0/O2 复编译原始输出。
  带桩依赖的真实方法行为对照通过 480 组，覆盖热补丁、父原型替换、
  getter、失败路径和两次异步恢复。实编译的 primitive computed key、
  局部控制流和闭包组合通过 96 组行为对照。未知对象键及需要额外求值顺序
  证明的 `super` 写入组合仍保持拒绝。
- `big.abc` 前 4,200 条复扫为 4,190 完整、1 拒绝、9 仅结构。
  第 4,096 条 `DetailPersonalDataLoadManager` 和第 4,102 条 `DataLoadManager`
  也已完整。12,561 份既有源码及位置表逐字节一致，最大分段 RSS 为
  235,503,616 字节。证据见 `build/review/detail-data.Sogs1Q/` 中
  `final-prefix/comparison.json`、`ctest-final.log`、`real-oracle.log` 和 `sdk/`。
- 下一条为第 4,098 条 `DetailRankViewModel`（7127649），首个失败方法
  为 7128369。全包和设备验收待完成。

## 条件展开的读取归属与成员引用边界（2026-11-24，Codex）

- 第 4,098 条 `DetailRankViewModel`（7127649）已完整导出。
  `saveExt`（7128369）的一次 getter 同时供应判空和 phi 保留边。分相
  求值复用完整选择范围的已有证明回放数组跨度。`loadNextRankWord` 内
  的执行器（7128137）把已完成成员调用的结果送入后续可选访问，早先的
  引用区间在同一索引上独立复核，保留 getter、接收者、条件求值和异常。
- API 12 beta3 / 18 的 O0/O2 均复编译真实输出。两个真实方法通过
  1,128 组带桩依赖的行为对照。API 12 beta3 / 18 O2 的新编译回归
  均由拒绝变为完整，384 组对照覆盖返回值、带 catch 的成员调用、
  `await`、getter、迭代失败和调用期间的方法替换。对应 O0 用例仍缺少
  跨合流的选择归属。另有 4 项固定编译对照通过。11 项定向 CTest 通过
  7 项，4 项失败在本次起点重现（`logical_reference_routes_test:93`、
  `logical_regions_test:767`、`call_spread_source_test:103`、
  `guarded_reference_arms_test:249`）。
- 前 4,200 条为 4,191 完整、9 仅结构、零拒绝。12,570 份既有源码和
  位置表逐字节一致，最大分段 RSS 为 242,057,216 字节。新增 200 条
  验证后，前 4,400 条为 4,383 完整、8 拒绝、9 仅结构。证据见
  `build/review/detail-rank.w3mmBh/` 的 `final-prefix/comparison.json`、
  `next-200/manifest.json`、`real-oracle.log` 和 `new-compiled.log`。
- 按顺序下一条是第 4,202 条 `BottomBarLeftView`（7217283），方法 7217988
  的 PC 227 成员调用读取尚未取得保留引用证明。全包和设备验收待完成。
