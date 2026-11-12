# big.abc 完整反编译基线（2026-10-28）

## 最新复验：条件构造的原始 phi 出口（2026-11-12）

完整记录从 **12,153 增至 12,154**，新增 **1**、零回退；仍有 **1,765** 条拒绝、
55 条非执行，共 13,974 条。新增 CommonInteractiveNoticeVMV2；两个 StockTrade
记录的条件对象构造源码变化已审阅，全部发布源码语法通过。固定回归 65/65、
专项 4/4、编译样例 73 组/161 个 ABC 通过；四份新 ABC 各 9,702 个运行差分
用例通过，六种语义变异由明确断言检出。旧二进制拒绝四份含条件数组的样例。
导出、合并与语法检查 436.0 秒；CLI 峰值 RSS 保守合计 437,911,552 字节。
最新证据位于 `build/review/codex-big-phi-construction/`。NavigationBar 对应缩减例的内层
构造出口已证明，但外层条件选择依赖仍未接通；完整反编译目标继续开放。

## 前次复验：跨 phi 的参数归属（2026-11-12）

完整记录从 **12,152 增至 12,153**，新增 **1**、零回退；仍有 **1,766** 条拒绝、
55 条非执行，共 13,974 条。新增 SkinCenterDetailPicPreviewer；MessageSender
一条既有完整源码变化已审阅，全部发布源码语法通过。固定回归 65/65、专项
3/3、编译样例 72 组/157 个 ABC 通过。四份新 ABC 各 3,024 个运行差分通过，
四种语义变异检出；候选索引覆盖复制、原始 phi、反排、逃逸及 200/201/400/800。
导出、合并与语法检查 433.7 秒；CLI 峰值 RSS 保守合计 506,118,144 字节。
最新证据位于 `build/review/codex-big-literal-arms/`。NavigationBar 的条件
对象构造仍未接通；完整反编译和整应用运行等价仍未完成。

## 前次复验：normal 条件臂内联合使用（2026-11-12）

完整记录从 **12,147 增至 12,152**，新增 **5**、零回退；仍有 **1,767** 条拒绝、
55 条非执行，共 13,974 条。全部 12,152 份发布源码语法通过。四条既有完整
源码变化已审阅：将原临时 phi 赋值收拢为条件/optional 表达式。
固定回归 65/65、专项 2/2、编译样例 71 组/153 个 ABC 通过；新四份 ABC
各 2,160 个运行差分通过，四种语义变异检出。复制、拆块、200/201/400/800
规模、foreign effect、证书及 AST 变异也通过。
最终导出、合并与语法检查 428.4 秒，CLI 峰值 RSS 保守合计 501,678,080 字节。
首轮四条回退已缩减并修复，之后重新整包验收；首轮结果不算接受基线。
最新证据位于 `build/review/codex-big-scoped-joint/`。NavigationBar 的嵌套
条件对象构造仍未接通；完整反编译及整应用运行等价仍未完成。

## 前次复验：混合 phased 条件（2026-11-12）

混合谓词前缀恢复及依赖组关闭修复后，完整记录保持 **12,147**，拒绝 **1,772**，
非执行 55，共 13,974 条；**新增 0、回退 0、既有完整源码文本变化 0**。
五条拒绝记录首次失败证据变化，仍计未完成。全部 12,147 份发布源码语法通过。
固定回归 65/65、专项 4/4、编译样例 70 组/149 个 ABC 通过；新四份 ABC
各 1,440 个运行差分用例通过，六种语义变异被检出。
最终导出、合并与语法检查 435.9 秒，CLI 峰值 RSS 保守合计 504,414,208 字节。
首轮两条回退已修复并通过整包复验，首轮结果不算接受基线。
最新证据在 `build/review/codex-big-mixed-condition/`；完整反编译目标仍开放。

## 前次复验：phased 短路条件（2026-11-12）

phased 短路条件前缀及候选存储修复后，完整记录从 **12,142 增至 12,147**，
新增 **5**、零回退；仍有 **1,772** 条拒绝、55 条非执行，共 13,974 条。
可执行记录完整率 **87.27%**，全部 12,147 份发布源码通过语法检查。
固定回归 65/65、phased/条件专项 4/4、编译样例 69 组/145 个 ABC 通过。
导出、合并及语法检查 422.8 秒，两个 CLI 峰值 RSS 保守合计 511,950,848 字节。
生产预算没有提高；临时索引预算释放与按 branch Commit 数预分配减少了开销。
最新输出与证据位于 `build/review/codex-big-phase-condition/`；详细边界见
[status.md](status.md)。完整反编译及整应用运行等价仍未完成。

## 前次复验：普通复合条件（2026-11-12）

普通路径的复合短路条件参数恢复后，完整记录从 **12,131 增至 12,142**，
新增 **11**、零回退；仍有 **1,777** 条拒绝、55 条非执行记录，共 13,974 条。
可执行记录完整率 **87.23%**，全部 12,142 份发布源码通过语法检查。
固定回归 65/65、控制/选择专项 5/5、编译样例 141 个 ABC 通过。
导出、合并及语法检查 420.3 秒，两个 CLI 峰值 RSS 保守合计 512,851,968 字节。
最新输出与证据位于 `build/review/codex-big-condition/`；详细边界见
[status.md](status.md)。完整反编译及整应用运行等价仍未完成。

## 前次复验：字面量分支（2026-11-12）

最新字面量分支归属修复后的整包结果仍为 **12,131** 条完整、**1,788** 条拒绝，
新增和回退均为 **0**。全部已发布源码通过语法检查；固定回归 65/65、字面量
专项 4/4、编译样例 137 个 ABC 通过。导出、合并和语法检查 435.0 秒，两个 CLI
峰值 RSS 保守合计 494,387,200 字节。最新输出及证据位于
`build/review/codex-big-object/`，详细能力变化和未完成项见 [status.md](status.md)。

## 前次复验：数组消费者（2026-11-12）

在 await 操作数恢复后，继续解除已验证私有展开数组的消费者限制。相同输入的
完整记录数从 **12,125 增至 12,131**，新增 **6**，**零回退**；仍有 **1,788** 条拒绝，
另有 **55** 条非执行记录，总计 **13,974**，可执行记录完整率 **87.15%**。
所有已发布源码通过语法检查。整应用运行等价和全部记录恢复仍未完成。

两个有界分片的导出、合并及语法检查耗时 **429.6 秒**；两个 CLI 的峰值 RSS
之和为 **522,731,520 字节**（保守合计上界）。固定回归 65/65、定向 10/10、
编译样例 133 个 ABC 全部通过。详细边界及剩余类别见 [status.md](status.md)。

本地最终输出：`build/review/codex-big-call/big-final/`；比较清单：
`build/review/codex-big-call/accepted-comparison.json`；测量与语法结果：
`build/review/codex-big-call/big-final-summary.json`。以下保留历史基线。

## 输入与复现

输入为 `samples/big.abc`（114,709,204 字节，sha256 `d22cdea7…bb242`），属于大型
支付宝应用：alipayportal 加 @alipay 系列 HAR，共 13,974 条记录。

- 复现命令：
  `python3 tests/tools/source_baseline.py build/regression/abc_structure samples/big.abc OUT SUMMARY.json`
- 机器可读结果：`tests/corpus/big-abc-baseline.json`。

## 基线（commit 91701e09，source-regression 构建，单进程）

| 指标 | 值 |
|---|---:|
| 墙钟时间 | 42.7 s |
| 峰值 RSS | 159.7 MB（低于 1 GB 上限） |
| 记录数 | 13,974 |
| 完整（status 0） | 1,176 |
| 部分（status 4，缺失成员已标明） | 83 |
| 拒绝（status 3） | 12,660 |
| 非执行（module context / no module） | 55 |
| 完整率（占可执行记录） | 8.45% |
| 已发布源码 | 完整 1.38 MB，部分 0.19 MB |
| 语法错误 | 0（共 1,259 个文件） |

语法检查由 `tests/tools/check_source_syntax.mjs` 完成：`.mjs` 按 ES module 检查；
`.ets` 先把 `import lazy` 改为 `import` 并擦除类型，再按 ES module 检查。
这样处理是因为用户已批准的 ArkTS 原生形式（`import lazy`、Sendable 类的带类型
字段）Node 无法直接解析。最初直接用 `node --check` 报出的 209 个"错误"全部属于
这两种合法形式。

## 历史复验（2026-10-29：try 内 guarded import 拷贝 + 嵌套 catch 范围）

| 指标 | 值 |
|---|---:|
| 墙钟时间 | 54.8 s |
| 峰值 RSS | 170.9 MB |
| 完整 / 部分 / 拒绝 | 1,522 / 1 / 12,396 |
| 完整率（占可执行记录） | 10.93% |
| 已发布源码 | 完整 2.39 MB，部分 0.00 MB |
| 语法错误 | 0 |

历程：1,176（最初）→ 1,460（phased 模块入口）→ 1,522（本次）。
`CleanupError::kHandler` 与 `ExceptionInputError:1` 已不再是主要原因。当前主要拒绝原因：

| 原因 | 记录数 |
|---|---:|
| `CreationContextError:3`（phased creator 中类的 static_initializer） | 4,342 |
| `FamilyFileError:1 > FamilyCreationCheck:17` | 2,233 |
| `FamilyFileError:1 > FamilyCreationCheck:13` | 1,480 |
| `SemanticProofError:3 > InternalValueReason:6`（未加 guard 的 local module 读取等） | 749 |
| `PhasedMethodError:5 > ExceptionPlanError:2 > CatchRegionError:3`（normal 流进入 catch，如优化后的 for-of） | 558 |
| `EvaluationError:2 > EvaluationObligation:0 > EvaluationShapeError:0` | 496 |
| `DefaultBodyError:2` | 491 |
| `FunctionEmitError:1 > AsyncCompletionCheck:19 > AwaitRegionError:1` | 438 |
| `FamilyTreeError:2` | 383 |
| `FamilyFileError:1 > FamilyCreationCheck:16` | 271 |

下面两节记录的是最初基线（commit 91701e09）。

## 拒绝原因分布与根因

| 原因 | 记录数 | 根因 |
|---|---:|---|
| `CleanupError::kHandler` | 11,175（88%） | 模块入口 `func_main_0` 含真实的顶层 `try/catch`（主要是 `_qf_globals_*` 注入的 `try { … } catch (e) { G["get$e$…"] = e; }`，以及空 `catch {}`）。模块根没有 owner，无法进入已支持 try/catch 的 phased 路线，只能走 cleanup-entry 路线；该路线只接受"poplexenv 后 rethrow"的环境清理 handler，因此整条记录被拒。 |
| `SemanticProofError:3 > InternalValueReason:6` | 286 | 待查 |
| `DefaultBodyError:2` | 285 | 待查 |
| `CatchRegionError:1` | 259 | 待查 |
| `ExceptionInputError:1` | 205 | 待查 |
| `TreeObligation::kDecisionPrefix` | 189 | 待查（受保护的条件放置） |
| 其他 | 约 260 | 长尾 |

## 输出质量检查（1,176 个完整文件）

没有发现语义错误。逐项结论：

- `static X = X;` 是用同名模块变量初始化静态字段，属于合法语义。
- `"" + a + ""` 是对 ADD2 字符串拼接的忠实还原。

以下属于可读性问题（语义等价，计划清理）：

- 未使用的帧别名 `let $localN = new.target;` 和 `let $localN = this;`，几乎每个函数都有。
- 循环体末尾冗余的 `continue;`：206 处，分布在 56 个文件。
- 函数尾部出现 `return void 0;`（共 204 处），可以直接写成 `return;`。

## 计划

1. 让模块根进入 phased 路线，使带真实 `try/catch` 的模块入口得到统一处理（预计覆盖
   约 1.1 万条记录）。这是对现有 owner 的扩展，不新增并行机制。
2. 补充可读性清理，并用 cohort 做字节对比，确保只改变上述冗余形式。
3. 逐一处理长尾原因。
