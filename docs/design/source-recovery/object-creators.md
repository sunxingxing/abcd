# 对象创建指令

2026-10-03：按用户要求优先补齐固定 `isa.yaml` 的 `object creaters`。
该组有 20 条签名、26 个编码格式。清单完整不表示实现完整。
ISA/runtime 身份遵循 `docs/reference/openharmony-v7.0-release.lock.json`：
runtime_core `3e147bb76e0b622cc2e4399ef954b030c0639691`，
ets_runtime `f04900cf951c66c2ea18b2bab5b591d5336c34b9`。

| 指令签名族 | 格式数 | 当前路径及边界 |
|---|---:|---|
| createemptyobject | 1 | 共同对象 AST，保留每次分配身份 |
| createemptyarray | 2 | 共同数组 AST；窄/宽 cache 编码 |
| creategeneratorobj | 1 | 需真实 generator owner 和完整暂停/恢复协议证明 |
| createiterresultobj | 1 | 本次贯通普通/异常相位 ValueIR、对象 AST 和独立验证 |
| createobjectwithexcludedkeys / wide | 2 | 尚缺对象 rest 的通用恢复及属性观察证明 |
| createarraywithbuffer | 2 | 共同数组常量及初始化计划；仅接受已证明元素语义 |
| deprecated.createarraywithbuffer | 1 | 显式拒绝；历史全局池布局不能当现代区域池 |
| createobjectwithbuffer | 2 | 共同对象常量及初始化计划；未证明的方法/访问器仍拒绝 |
| deprecated.createobjectwithbuffer | 1 | 显式拒绝；须独立历史 profile/池解析 |
| createregexpwithliteral | 2 | 尚缺 pattern/flags 解析和原生 regexp AST |
| newobjapply | 2 | 共同构造接口支持实际类/函数创建来源与未逃逸的完整数组；未知目标/数组仍缺证明 |
| newobjrange / wide | 3 | 共同 constructor operands、CallPlan 和 ConstructExpr |
| newlexenv / wide | 2 | 共同环境/cell 生命周期，环境对象不会打印为 JS 值 |
| newlexenvwithname / wide | 2 | 同上，scope literal 是调试命名证据 |
| createasyncgeneratorobj | 1 | 需 async generator owner 和请求/恢复协议证明 |
| asyncgeneratorresolve | 1 | 需同一 owner 的完成协议；不可单独改写为 Promise.resolve |

## 公共接口

复用 `SemanticOperation` / `ValueOperation` 的类型化变体及 exhaustive visitor，
`SemanticEffects`、`OperandView`、`EvaluationShape`、`ExpressionConstants`、
`ExpressionForest` 和同一个 AST/printer。normal 与 Before/Commit/Catch 图共享
操作描述，后者另核对原异常归属。没有按 group 或样本新增 body writer。

按语义区分固定字面量分配、输入构造的记录、用户 constructor 调用、词法环境及
协程 owner 协议。它们共享上述接口，但不具有可互换的输入或效果契约；不为了
减少类型数量给所有操作加一个含可选字段的父类，也不从 opcode 名字派发语义。
新增创建形式必须接入这些接口和独立验证后才能计为源码恢复。

## 迭代结果对象

`LiftIterResult` 保留两个真实寄存器输入；共同 semantic lifter/importer 使用
`IterResult` / `ValueIterResult`，保留 allocation/may-throw 及正常完成才更新 acc。
`RuntimeCreateIterResultObj` 使用 `flag.IsTrue()`；`JSIterator::CreateIterResultObject`
按 value、done 顺序建立可写、可枚举、可配置的 own data properties。
这是新对象，每次执行均有不同身份，不能作为常量消除或复用。

`IterResultConstant` 在方法常量解析中仅建立一次语言规定的两个名字，所有创建
点复用其 NameId。forest 输出现有 `ObjectExpr` / `DataProperty`，独立 TreeFlow
检查属性数量、顺序和原创建来源，TreeSemantics 另检查实际键、输入及精确 true
转换。已证明布尔的 canonical operand 直接输出；其他 Language 值使用严格等于
true，无 truthiness 替代、用户 coercion 或可变全局工厂调用。

工作与额外空间均按操作/使用数线性计费；属性 arena 在构建前按固定 schema
数量准入。测试覆盖 1/2/200/201/402 次创建、三种既有动态 profile、普通/异常
图、直接/计算/布尔 flag、原始输入对应关系和伪造 AST 拒绝。native 对照独立
核对身份、descriptor、getter 顺序、异常值、全局工厂污染及 inherited setter。

## 后续义务

优先继续 regexp、对象 rest 和 apply 构造的共同表达式恢复。regexp 必须区分
pattern 在创建处的异常与非法源码字面量导致的 parse-time 异常；对象 rest 不能
为排除键额外读取 getter；apply 不能把按索引取数组参数误写成任意 iterator spread。
保留历史格式和完整 generator 协议矩阵，既有 owner 子集不算整组完成。
阶段一 fixed-five 的完整 record 验收仍独立，不以新增操作或测试数量替代。

### 阶段一实际使用与表达式组合

2026-10-03 只读检查固定五份 ABC 的全部方法，解码失败为 0。正则创建、
excluded-keys 和 newobjapply 未出现；缓冲对象创建分别为
524 /1480 /179 /62 /2 次，所有相关 literal 都没有 method/accessor tag。
检查读取 ABC 与固定解码/池/字面量接口，不读取配对源码，不改变上述完整覆盖目标。
证据 /tmp/abcd-creator-census-summary.log、/tmp/abcd-buffer-creator-census-summary.log。

迭代结果对象虽然不是缓冲 aggregate，仍是普通、拥有输入的创建表达式。
共同 LiteralPlan 的 expression 候选与 PhaseCorridors 现均识别 ValueIterResult；
原使用普查、laminar 初始化区间、异常签名及 AST 对应关系继续独立验证。
同一个 Lower / ObjectExpr / DataProperty 输出可嵌入空/缓冲对象的 record，也可
直接作为原生成员调用参数；没有新增专用 writer 或无类型创建父类。
共享/逃逸的 record 不获重复构建许可，缺失 nested ownership 继续拒绝。

## Apply 构造

两个 cache 宽度使用同一个 `ApplyConstructorCall` / `ValueConstructApply`。
输入仍分别为寄存器中的 constructor 与 acc 中的数组，不把数组当成一个参数。
固定 `RuntimeNewObjApply` 要求真实 JSArray，读取一次 ArrayLength，再依序
GetProperty 各索引；最后 `NewObject` 使用同一个 func/newTarget。它没有调用
数组 iterator，但其 Proxy 分支未先检查 IsConstructor：非可构造 target 的 Proxy
仍可能读取并执行 construct trap，普通 JS new 则先拒绝。这由固定
`runtime_stubs.cpp::NewObject` 和 `js_proxy.cpp::ConstructInternal` 源码确认；
没有将跨引擎普通构造器对照当成该边界的验证。

`CallArgumentUses` 建立一次 canonical 使用普查，跳过已证明的 alias 和 literal
receiver 初始化；stored self-reference、其他观察、phi/catch 暂存仍计数。
CallPlan 与最终 AST 语义检查分别使用原图重新检查，只有唯一外部使用的完整
新数组能恢复。另要求 constructor 的 canonical SSA 来源为实际 ValueClassCreation，
并保留其创建 OpId；原 ClassTree 的身份、字节码、完整成员正文与捕获校验继续有效。
这证明该值始终是创建出的类构造器，不假设任意参数/宿主返回值在生命周期内
保持 JSFunction。未知 constructor/getter 结果、数组参数、共享/逃逸数组和普通
对象仍分别类型化拒绝。其他已证类型及完整 Proxy 差异待继续建模。

构造 AST 共用 `ConstructArguments` 类型化接口：显式 `ArgumentRange` 或拥有
原创建子树的 `ArrayArguments`。顺序证书允许内联时，现有对象 property cursor
按元素顺序打印为 native 参数列表，不产生 spread、Reflect.construct 或动态工厂。
原 array 节点和各 initializer 的来源区间保留；资源耗尽差异遵循既有 V3 范围。

constructor 取值之前存在较晚的 getter/其他原始效果时，保留原数组快照和效果顺序，用同一个
ConstructExpr / MemberExpr / ArgumentRange 输出按索引取参。独立校验核对静态
长度、从 0 开始连续索引、准确 snapshot 绑定和数组的唯一外部使用。
数组本身的创建与元素表达式留在原语句，不为外观把 getter 提前。
原生表示分别是 `new ctor(value0, value1)` 和
`const args = [value0, value1]; observe(); new knownClass(args[0], args[1])`。
未知 getter 直接提供 constructor 的形式不被这条顺序证明自动授予构造语义。

使用普查、array-size 索引和输出容量准入均为线性遍历；较长参数列表的
MemberExpr/数字 key/快照 leaf 在生成前逐项计费。既有 range 构造复用相同
AST/printer，原 API 不被 reinterpret 为 apply。完整组验证与任意数组恢复仍开放。

已准备、没有父 cell/module 依赖且没有 initializer/defined-member 投影的类，
通过计费的 CheckClassParentScope 进入同一 phased forest 与独立操作数验证。
没有擦除 exception 图来冒充 normal 输入；其他类仍需完整 phase capture/projection
桥。测试的 class constructor 正文由文件中实际字节码解码、准备，不是 placeholder。
低层 phase fixture 另建立明确的 handler 图，类创建保留在 protected region 之前；
这不代表实际 record 的 phased class reader 和捕获 gate 已全部完成。

### 直接函数身份复用

规则 63 将 apply 的 constructor 来源检查抽取为共同 `DirectFunctionObject`
类型化接口，CallPlan 与最终 AST 校验都从原 canonical SSA 来源独立调用它。
接受实际 ValueClassCreation，或 kind=Function/home=CurrentFunction 的
ValueFunctionCreation；不按名称、目标源码或样本路径推断。无需虚基类或
另一套 body writer；normal/phased、数组内联/快照和 native ConstructExpr
继续走已有公共路径。检查是常数时间，不增加 per-call 图扫描或持久缓存。

固定 OH7 `runtime_stubs-inl.h::RuntimeDefinefunc` 返回工厂创建的直接函数，
`runtime_stubs.cpp::NewObject` 将这种身份送入
`js_function.cpp::JSFunction::ConstructInternal`；后者先检查 IsConstructor。
原生 new 同样在参数求值后检查可构造性。对象的属性或 prototype 变化不能
将直接函数身份变成 Proxy；因此也可打印构造 arrow 的原始 TypeError 行为，
不将 arrow 错改成可构造的普通函数。未知函数参数/getter、绑定函数及 Proxy
没有这项来源证据，继续拒绝。完整创建 occurrence、真实 child 正文、捕获和
函数 ABI 仍由原文件族管线校验；这个接口不授予正文省略权限。

文件内真实 factory/DEFINEFUNC/constructor 字节码回归覆盖三动态 profile、
两种 cache 宽度、normal/try-catch、空/两个 getter 参数以及 1/2/200/201
连续构造。额外 arrow 用例核对原生失败及异常返回；读取隐式 new.target 槽
的未闭合正文仍拒绝。native oracle 按 length/index 独立复制参数，污染
Array/iterator、Reflect.construct、Function.prototype.apply 和继承的索引
getter/setter，核对身份、返回对象、getter 顺序和任意异常值。
这不是 Ark VM 执行证明，也不表示整个 object creaters 组完成。

### 宿主保留 apply 构造分派（2026-11-23）

成员读取、参数、合流和捕获都可能提供相同的未知构造值。固定版 Ark 通过
全局对象上的 `requireNapi` 加载原生模块，NAPI 初始化用普通 Set 安装该入口。
仅有模块请求名和成员名无法证明这条读取链始终交付直接构造器。见
[Module loader](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/module/js_module_source_text.cpp#L312)
和 [NAPI engine](https://github.com/openharmony/arkui_napi/blob/464170c9c1faba39f56549a13d232d51740a49d3/native_engine/impl/ark/ark_native_engine.cpp#L485)。

与显式接收者调用相同，嵌入端可给 `BuildRecordSource` 提供原 realm 的不可变
词法原语 `HostOperationBindings::construct_apply`。原语接收原始构造器值和新建的
私有参数数组，保持固定版 `RuntimeNewObjApply` 的索引读取、构造派发、
`new.target` 和异常完成。构造规划仍优先采用已证明的直接函数创建身份。
需要宿主分派时，`ConstructExpr` 仍使用同一实参所有权证明，但该数组作为一个
实际值交付原语。已提前求值的数组沿用原临时变量。独立指令对应检查还原两项
输入和原异常完成，作用域检查验证宿主名称及遮蔽，制品清单按实际使用写入
`host_operations.construct_apply`。该原语保留 Ark VM 的构造分派，包括 Proxy
的行为。CLI 自动使用下节的原生输出规则。无法证明等价写法时，在原 apply PC
报告构造分派未能恢复。

原有 canonical 使用普查和求值验证继续覆盖数组所有权。每条构造只增加常数
时间的能力查询和表达式派发，没有按调用遍历图或重复索引数组。已逃逸数组、
外部数组和非数组仍由相同的参数证明拒绝。回归覆盖真实 O0/O2 编译产生的成员、
解构别名、参数、条件合流、闭包捕获、await 后构造和循环内 try/catch。字节码
单测另覆盖 cache 宽度、先后 getter、内联与保留数组、错误派发和宿主名称冲突。

桌面 Ark 复验曾通过 CLI 临时暴露该能力。现在保留在嵌入 API 下，由目标 realm
声明已安装的不可变词法标识符。输出清单仍使用 `host_operations.construct_apply`。
宿主原语用正常
动态函数 ABI 接收两个形参，构造器在 `a3`，参数数组在 `a4`，核心指令为
`lda a4`、`newobjapply 0x0, a3`、`return`。在测试 VM 中先初始化只读词法
绑定，再运行复编译的记录。

动态 Ark 前端拒绝字符串形式的模块公开名。宿主制品优先使用已有
`ClassifyMemberKey` 确认的 `IdentifierName`，与 named import 和 re-export
采用相同语法条件。只有字符串形式能表达的公开名仍完整转义，允许支持该语法
的目标前端消费。普通 JavaScript 输出保留已有拼写。需要 ArkTS 或 concurrent
语法的记录仍执行原有的不可表示名称检查。

### 默认导出的 Ark 展开构造

使用 `abc_structure INPUT.abc OUTPUT_DIR --value-source` 即可。工具根据字节码和
求值证明选择构造写法。旧命令中的 `--host-construct-apply NAME` 整段删除。

固定动态前端的 `NewExpression::Compile` 对包含展开的参数列表调用
`CreateArray`，再由 `PandaGen::NewObjSpread` 生成 `newobjapply`。已证明
构造器分派等价的调用沿用普通输出。对其余构造，具有同文件归属证明的模块和
脚本可以输出原生 `new ctor(first, ...rest)`。私有数组必须是该调用的内联
实参，构造计划必须含实际展开，全部求值和抛出顺序仍经原有校验。脚本目标由
`GlobalScriptOwner` 提供，文件族读取再次核对相同文件与 owner。
打印器沿用参数子树，通过现有 `.ets` 制品路径标记实际使用的 Ark 语法。脚本
根保留入口声明检查，操作数对应复用该树已验证的源码流。不能在同一文件保留
两种目标语义时继续拒绝。

展开事实由数组构造计划在验证步骤时记录，下游按 allocation 查询，独立 AST
校对原调用及数组 UseId。实际数组已在此前构造、存在其他观察者，或者实参
没有原始展开时，不能靠新增一次迭代让前端重新生成 `newobjapply`。这些
情形仍按原有分派和所有权条件处理。新增判断是一次索引查询，打印时只检查
该调用实际拥有的参数列表。

[脚本回归](../../../tests/integration/script_construct_spread.py)用相同 SDK 对 O0/O2
编译输入与恢复文本进行重编，检查正常、相位、成员和入口保留 `newobjapply`。
在 DevEco Previewer 上，两侧的 Proxy 构造陷阱与 `new.target` 一致。Node
普通构造对同一个不可构造的 Proxy 抛出 `TypeError`，不会读取该陷阱。
