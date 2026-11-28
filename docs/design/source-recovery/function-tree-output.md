# FunctionTree 与功能优先的部分源码输出

2026-09-28 用户讨论后的设计修订；本文件是当前输出策略与投入顺序的依据。
这是设计变更，不代表相关接口已经实现。旧文档中“验证/发布义务全部闭合才允许
输出”、新增 budget/receipt 设施作为功能前置的要求，由本文替代。

规则173迁移起点：RecoveryFlow承担现有source-side事件图构造，干涉分析
只消费定义/读取/完成边，不再访问FunctionTree。参数body-entry、empty
声明undefined、赋值、catch和update成功写回有typed定义，truth/nullish
分支及throw/return/jump/resume有typed完成边。LegacyFlowProjection仍从
旧planner提供初始化/省略事实；原IR事实交接、异常scope退出/捕获单元
及共同def-use尚未迁移。不能把这次抽取称为统一变量恢复已完成；明确
职责、旧判断退出与验收见unified-variables.md。

规则172实现补充：共同语法图的后向 may-liveness 为私有 copy 存储建立
干涉事实，成功写入与可抛求值分点；保留异常、循环、await/yield 与 cleanup。
无干涉的一对存储还须通过初始 undefined 死值、初始化先后、词法解析和
原生 for-let lifetime 证明。typed storage map 同时贯通 printer、结果存储
投影和 class-self 引用；不修改 canonical IR 或按循环自增形状匹配。
冗余 store 的 inert 剩余结果可省略，来源覆盖全部原 owned descendants；
已转发 RHS 保留实际目的范围。finally/多变量组合仍有保守精度边界。

规则171实现补充：family原生命名预检从保留的statement/parameter根沿
共同replacement遍历实际目的，省略store不再用旧目的覆盖结果。
GetValue投影抑制新的隐式name，assignment/property/field的真实子目的
仍按语言NamedEvaluation处理。因此有唯一有序读取的直接function/class
快照可共用转发；严格资源合同暂保留可能新增name-wrapper分配的快照。
原求值/异常/作用域证明保持，不放开一般默认参数的正文分离和作用域义务。

规则170实现补充：class-self命名分析跟随实际binding投影的表达式归属。
私有快照RHS移入heritage时，在新增类名环境内检查它的真实自由引用；
别名读取检查最终保留的SymbolId，常量替换不再产生虚假的绑定引用。
共同planner移除已省略statement根、沿replacement边遍历，不还原字节码
形状；覆盖完整family及类成员/静态初始化。仍使用原name wrapper保留
runtime name并避免新增遮蔽，直接function/class快照命名目的缺口未放开。

规则165实现补充：共同分阶段EvaluationPlan允许await/yield root消费
暂停前已经证明的eager operand子树。暂停节点留在原root，沿用effect
interval、单次使用、availability及最终catch snapshot校验；原FunctionTree
直接承载AwaitExpr/YieldExpr的复合operand，printer无需新分支或文本替换。
这改善实际PasteBoard/PageA/PageB的await表示，不改暂停/恢复协议或默认
合同；一般SSA消除、更多控制路径与其他结构门槛仍须独立实现和验收。

规则166实现补充：phase调度将控制consumer加入候选forest的现有
拒绝分区，避免先前getter融合选择阻塞纯比较。结果使用同一FunctionTree
条件表达式：getter/调用保留原效果与异常root，纯后缀进入if；最终
独立验证不允许branch承接effectful child。没有新writer或源码文本
优化，字节码来源/变量身份和原操作数顺序沿共同流程保留。

规则169实现补充：在已验证树内按同一执行activation、保留观察序和
词法环境等价转发唯一使用的私有statement快照。使用原RHS/ExprId与
共同replacement投影；loop语法按保留child prefix counts打印，不匹配
保存/分支序列。GetValue、catch、先求值的状态读取与暂停均保留，直接
function/class NamedEvaluation仍须补投影后的目的证明；不盲删phase
分支的异常约束。已有部分源码仍可输出，不因这一优化增加发布门槛。

规则168实现补充：同一完成后序分析传播“表达式正常完成的结果仍保存
在哪个可写声明式绑定”事实。赋值/prefix/sequence/路径join共用该规则，
目标已持有同一结果时仅投影掉重复PutValue，原RHS仍在原位置执行。
不消除member setter，不将postfix旧值或await/yield恢复结果当成已保存值；
暂停之后的内层赋值可重新建立事实。不改变canonical树或新建writer。

规则167合同边界：共同record输出保留原RouteInputIdentity的实际
SourceContract，包括显式语言数值/构造模式和标记为incomplete的结果。
PrintedSource的默认合同不能覆盖已经选定的family语义；工具应序列化
artifact携带的typed合同，不能仅依赖顶层选项标签。此字段不授予平台
可执行或完整语义验收资格。

## 1. 最终表示和职责

最终表示就是现有 `FunctionTree`：语句/表达式 AST，加符号、作用域、捕获和来源
关联表。沿用 C++20 variant、强 ID、连续节点数组和共享 printer；不新增“最终 IR”。
RegionPlan 表达控制组合，EvaluationPlan 决定表达式和临时变量，绑定/cell 分析
决定声明与捕获；它们共同构建 AST。CFG 保留作分析依据，不直接驱动文本打印。

目标打印入口直接消费 `const FunctionTree&` 及输出上下文。FunctionTree 不必先
经私有工厂成为“已验证且不可变的树”；不增加 verified 标记、准入 token 或新的
VerifiedFunction 包装。打印期间树不可被并发修改，这是普通所有权要求。
已有 VerifiedFunction/PreparedFamily 和严格发布接口暂保留兼容，不集中拆除；
新功能及部分输出复用它们底层的同一个 printer，不依赖它们取得输出许可。

Printer 处理节点、名字、括号、转义、标签、注释和已有输出位置；不识别字节码
模式，不补推 CFG、finally 或闭包，不调用专项 body writer。无原名可用合成名，
无独立 PC 的结构节点保留结构来源；不补造原名、类型、PC 或可执行占位行为。

## 源级局部变量与捕获 cell 初始化（规则 164）

空let的Local与CompilerTemporary消费同一first-completion/全部观察/
lexical confinement结果，在原赋值处投影初始化声明。Local保持原名、
let和存储，不参与私有常量/复制删除。RHS的调用、分配、异常、暂停和
NamedEvaluation仍在原发生点，AST/SymbolId/origin不改变。

FunctionExpr及class成员/静态初始化的capture边在创建处进入共同
观察census；创建不读取cell的值，却是它开始能被外部调用观察的时点。
创建早于赋值或在RHS内时，首次完成证明不成立，保留原声明和赋值。
capture后可以修改cell，不能从父函数无写推断const。module alias
仍可能在重入中被读取，不因局部first-store证明而改动其初始化。

逃逸cell的声明还需保留动态环境身份。目前用原ScopeId与打印声明
owner的scope相同证明activation相同；外层循环共享cell不得下沉为
每轮cell，原循环体自己的每轮cell可以就地初始化。这是当前保守的
环境等价证明域，不是语言禁止跨scope恢复；一般不同scope的activation
等价及每轮cell重建仍开放。nonescaping Local复用原词法包含证明，
可以跨嵌套block初始化，不引入CFG同块、邻接或编译器形状条件。

算法复用本项目既有初始化census、DFS scope区间与common printer，
没有外部实现或新依赖。语言依据为固定ECMAScript 2024的Lexical
BindingEvaluation、InitializeBinding与CreatePerIterationEnvironment。
新增容量统计按E个expression及C条closure/class capture边计O(E+C)
时间/空间；原观察遍历按节点及capture边线性进行，名字解析的原排序
成本另计。一个creation的capture数不受expression数量限制。0/1/
200/201/400/800、正反arena、旧值/共享身份/异常/暂停、实际三profile
解码及ABC-only证据见status.md；阶段一完整gate和暂停范围保持。

## 共同表达式观察与逗号值投影（规则 163）

BindingInitializers的原完成census记录postorder，按typed expression/
operator和全部child完成汇总ExpressionEvaluation。参数body-entry、
原声明完成/词法与执行包含以及已证明的copy投影供binding读取证明；
不凭可变/不可变、同块、opcode、名字、样本或固定序列猜测可省略性。
纯左操作数可从comma投影到原right，unknown global/member/coercion、
TDZ、写、分配和await/yield保持。一般默认参数表达式仍是既有表示缺口。

printer保留value-result类别、实际parent grammar和调用receiver；
typeof unresolved global仍先GetValue。命名目的中的function/class
保留必要comma envelope，不能引入新name或self binding。被省略的
纯子树用迭代事件映射到非零normalized result span，原ID/origin/
ownership/anchor保持，不新增transport拒绝条件或zero-range豁免。
原AST不修改；一般dead statement/right pruning和更精确的read可用性
仍开放。构建、独立行为、实际ABC-only证据及暂停范围见status.md。

## 循环进入程序与 for 初始化（规则 151）

LoopSyntax继续在已验证的canonical FunctionTree上投影，保持原控制、
求值、绑定和来源。共同statement/expression ownership遍历记录每个
loop进入、结束之间的SymbolId写入，选择条件实际读取且loop内可能
写入的绑定作为初始化种子；这项选择用于恢复循环携带状态的表示，
不是语言准入规则。仅读取的外部边界值准备留在原语句中。

初始化根形成一个按源码执行顺序排列的进入程序，能够跨任意无绑定/
label的透明block，不要求根与loop同块。每个根保存原StmtId与父block
boundary；原normal Expression/Block/If复用同一完成代数。种子前的
定义索引向左扩展整个程序，所有中间操作及被覆盖的写入仍按原顺序
执行。定义索引是保守的候选写入索引，不假称精确reaching definition；
不重排、回放producer、合并存储或推断新变量。控制相关分支/handler/
label/声明边界保留，TDZ/捕获/异常义务不能靠布局猜测。

共同printer输出`for (initializer; condition; update)`，即使没有恢复
update也可保留原body中的更新/continue/break。原ExprId/StmtId、作用域
与anchor事件保持，移动的根只在初始化位置打印一次。表达式初始化
不创建新的lexical declaration或每轮环境；for let及每轮捕获仍未恢复。
首次条件失败时也必须执行初始化，throw保持原handler，await/yield
保持原暂停、拒绝及throw/return请求行为。

语言依据固定[ECMAScript 2024 ForLoopEvaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-statements-and-declarations.html#sec-for-statement-runtime-semantics-forloopevaluation)。
项目自有实现维护在loop_initializer/loop_syntax/common printer，无新
依赖/第三方代码。N为statements/expressions/children/symbols/scopes，
新增进入程序分析为O(N)时间和O(N)预算化存储；每个候选程序属于唯一
进入位置，不逐loop或symbol重复遍历body。含既有transition的总成本
仍为O(N + R log N)，打印成本另含实际输出字节和anchor索引。
源码完整性不是语义/风格全部验收，原normal completion value范围同下。

绑定/handler/label边界、声明初始化、间接或heap-location写入的种子、
一般分离继续程序、phi/numeric-update私有存储消除仍是表示缺口。
这些情况保持原完整语句，不成为新的整函数拒绝或样本形状匹配。
真实三profile解码、透明块/依赖链/TDZ/handler/async/generator/来源范围
及实际record证据见status.md；暂停的full suite/RSS未恢复。

## 循环继续程序与原生 for 更新（规则 150）

LoopSyntax的共同LoopCompletionMeaning区分normal、owned break与owned
continue。原LoopStmt/FunctionTree保持不变；在已验证树上按条件读取的
SymbolId寻找绑定更新，用同一函数的唯一定义索引扩展依赖，并保留两者
之间的全部操作。所得有序继续程序投影到`for (; condition; update)`，
不匹配++、opcode、寄存器/PC、样本名或局部编译器序列。

继续程序必须覆盖原loop的全部continue目标；这是共同完成路径覆盖，
不是固定数量的模式准入。compositional Block/If用comma/AND/conditional
保持原执行/停止次序，break/return/throw留在body并跳过update。只省略
无效果的最终constant completion/continue，原ExprId/StmtId和anchor仍
保留输出事件；body中的其余语句保持原block/scope/handler。原bound-
name/label检查保护作用域，Try/声明等无法表达的completion保留原位。

语言依据为[ECMAScript 2024 ForBodyEvaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-statements-and-declarations.html#sec-forbodyevaluation)
和LoopContinues。当前初始化项为空，不创建for lexical declaration的每轮
绑定环境，也不猜测原初始化/变量名。AST ownership census/Euler区间和
符号定义索引是本项目实现；无新增第三方代码或依赖，维护在loop_syntax/
loop_transition/common printer。N为statement/expression/child/symbol/scope
规模，R为依赖读取：O(N + R log N)时间、O(N)空间；disjoint程序只扫描
固定次数，依赖用二分区间查找，不逐变量重复遍历CFG。原预算耗尽保留
typed错误，单位测试检查400→800 work增长，不恢复暂停的RSS/benchmark。
当前输出是function/ESM，函数返回保持原explicit ReturnStmt；这里的
normal摘要表示完成控制，不把循环语句的内部completion value当作
script eval结果或用于恢复返回值。没有新增script打印入口。

跨binding/handler、member-location alias更新、一般多入口继续程序、
native initializer/每轮binding与phi/update临时值消除仍是表示缺口，
不描述为语言/VM限制。具体解码/独立行为、scope/throw/await/yield反例
及实际record证据见status.md；两个实际for不能代替阶段一完整body风格。

## 私有结果的初始化声明（规则 154/155/156/157/158/159/160/161/162）

规则162将任意owned表达式中的identifier store完成纳入同一census，
共享child ownership按语言从左到右观察，RHS完成后才记PutValue。
语句控制子程序、logical RHS与conditional arm提供执行区间，
首次完成store及全部观察包含证明可用性和activation生命周期；同一
constant/copy图消费ExprId，不再要求赋值独立成为ExpressionStmt。
声明投影仍复用原词法包含证明，源变量的声明/赋值位置和命名语义保持。
普通block按顺序执行，不人为切断可用性；词法名字仍由共同scope解析
保护。各读取的原lexical/projection owner在一次索引pass中解析，
RootLifetime同时检查原生声明的打印区间，包含prospective for let，
防止复制消除后使loop外读取引用已缩短为loop内的原存储。canonical
SymbolId scope可见不能替代这项实际打印生命周期义务。

独立语句copy可整体省略；嵌入copy在原位置投影到原pure RHS，保留
赋值表达式的结果、括号/receiver语义及原表达式/RHS来源范围。该RHS
仍是实际读取，共同词法解析必须验证；不能沿用已删除语句RHS的
conditional-retention豁免。短路未执行、另一条件arm、赋值前/自读、
后续写、捕获、loop退出和handler旧值保持必要存储。未新增producer/
opcode/样本名单、同块/邻接、PC/register或copy数量条件。

执行区间包含是当前保守可用性证明域，不以它定义语言限制；跨区间
精确reaching definitions、一般SSA干涉仍待贯通。连续纯值读取的comma
表达式可能保留，后续需要共同dead-expression投影，不拒绝完整函数。
72三profile实际lexical cell解码的普通实参和成员写入都验证共享Local；
独立参数顺序、分支、暂停、身份和嵌入RHS遮蔽证据见status.md。

规则161将声明完成作为同一初始化模型中的事件。DeclarationStmt的RHS
先扫描，在无更早绑定观察时记录完成；无initializer的let在该位置
初始化undefined。无owned写或未知capture/module逃逸，且共同观察包含
证明覆盖声明activation的读取时，原声明成为不可变复制根。target仍
消费既有首次store/生命周期与共同词法解析，不新增同块/邻接/生产者
名单、寄存器/PC或复制数量限制。共同Confined接口同时服务原私有
store和原生声明，避免两套包含语义。真实局部的“空声明＋第一次赋值”
也使用同一个FirstStored接口；初始化后在观察activation内单写稳定的
保留存储可供复制共享。原声明和赋值不合并或移动。被常量传播删除的
store不提供保留根，这是存储存在性义务，不是第二个编译器形状准入。

保留原DeclarationKind、scope和RHS，真实let不改成const；原function/
class的NamedEvaluation、分配/getter/call效果与await/yield初始化的
次数、抛出和完成位置不变。声明前/自身RHS的TDZ读取、后续写、被
捕获cell以及跨activation/作用域退出的私有快照继续保留。不会从
没有本地写或相同SymbolId推断外部module/capture稳定，也不回放RHS。
当前要求声明先于全部绑定观察，是共同first-completion证明的保守域；
已有更早读取不导致整个函数拒绝，继续打印原声明和复制。更精细的
独立观察支配/活跃期证明仍是一般SSA分析的缺口。
规则161当时first-store投影只收集直接ExpressionStmt赋值；规则162已
贯通实参内AssignmentExpr的共同表达式完成/观察投影。72
三profile实际lexical cell解码中，36成员写入的原共同早期快照已可
共用Local，独立key/Proxy setter行为另验；没有field/opcode生产特例。

规则160在同一复制图中加入隐式初始化根：无本地写入且无未知capture/
escape的Parameter、CatchParameter和FunctionSelf。body进入、handler
activation及函数创建分别提供初始化事实；既有first-store/观察包含和
共同词法解析仍证明每个目标的可用性、生命周期及绑定身份。默认参数
表达式中的写入同样计入，不把零写的Local/Capture/Module当作已初始化。

参数还必须没有mapped arguments联动：非严格、非箭头、simple参数列表
可通过arguments改变formal，保留旧值复制；strict、arrow、默认或rest
参数列表没有这种隐式写通道。CallableKind/Strictness/Parameter提供
语言事实，不根据样本名字、opcode序列、PC/register、同块或复制数匹配。
catch退出/finally和条件首次store、source重写或遮蔽仍保留必要存储。

canonical capture目前接受Local/Capture lexical cell，不接受原调用槽
Parameter；本轮通过有效family的Local cell及子函数修改验证旧值，未
扩展capture域或声称原formal直接捕获完成。独立JS oracle另对生成源和
reference同位置插入arguments写入，验证mapped/unmapped参数的旧值；
这是测试层耦合视图探针，不是native arguments字节码恢复的验收证据。

规则159将同一不可变存储证明用于非literal复制。单写、未capture/escape、
首次store支配全部观察且生命周期包含的私有producer保留原存储；其
SymbolExpr复制链可共享该存储，原分配/call/getter/await/yield只在原处
执行。读取使用原ExprId和parent context，名称来自保留的SymbolId，
不重命名原变量、不重算producer，不合并可变phi/cell或恢复原用户绑定。

共享存储还必须保证读取的词法名字仍解析到该producer。共同
TreeScopeCheck的spelling group/activation接口批量解析实际发生点的
canonical ScopeId；既有初始化/投影owner证明提供打印后的生命周期，
源copy处的availability沿同一包含关系传递。每个scope/query只遍历一次，
没有逐引用祖先扫描。真实内层遮蔽保留复制，兄弟作用域同名不阻止传播。
这项检查证明绑定身份，不是同块/寄存器布局准入。

被删除copy的RHS不再是实际读取，不能因此要求额外根名称可见性。若
该copy必须保留且RHS位置被遮蔽，则通过一次有界依赖worklist保留必要
上游存储；其他分支可继续共用根。循环零轮/退出读取、finally旧值和
mutable目标仍遵循原证明，不以更多局部匹配扩展。所有省略store/RHS
保留原boundary零range，原读取和anchor继续有独立生成位置。

当前私有存储、原生声明和上述隐式入口绑定使用共同初始化/不可变证明。
没有显式声明完成证明的source/cell、外部capture/module不可变性仍待
贯通，不能只以本函数写入数为零推断它们不可变或已初始化。
名称解析保守保留canonical
绑定；被删除同名声明可能还造成
冗余存储，是表示缺口，不是语言不变量或整函数拒绝。一般SSA干涉、
捕获每轮环境与全body/style仍开放。

规则158在同一初始化证明上建立原始值常量格。只有已经证明首次完成
store支配全部观察、生命周期包含且无capture/escape的私有单写绑定，
才参与传播；TreeLiteral定义提供原始值，SymbolExpr复制提供依赖边。
这是已有类型化原始值域，不匹配opcode、producer列表、寄存器、PC、
同块或复制数量。对象/数组/function/class分配、getter和调用保持原存储；
真实local/cell/formal、可变绑定、提前/RHS读取及外层/handler旧值保持。
不进行算术求值、SSA合并或原变量名推断，数值/构造契约不改变。

SymbolId索引依赖链与有界worklist将原TreeLiteral的ExprId沿每条复制边
传播一次，不重复扫描复制链。移除对应私有声明和纯store；每个实际
读取继续使用自己的ExprId/生成范围，字面量按真实parent context进入
共同TreeOperandGrouping（例如数字member base及负数指数base）。原store
及其RHS在原boundary保留零范围，所有anchor继续有位置。canonical AST
不变，不通过多次打印定义ExprId覆盖读取来源，也不回放分配或效果。

loop进入程序使用一次非省略root前缀计数，空区间不生成前置表达式；
两个有序cursor只为实际项打印逗号，省略root仍处理原boundary。可声明
后缀必须包含实际声明，避免空`let`。这延续共同ForDeclaration语法投影，
不是新布局条件。分析线性、有界，打印按实际输出字节计费；重复的较长
原始字符串仍可能扩大输出，不宣称源码体积或全body/style验收完成。
新测试覆盖长复制链、正反arena、200/201/400/800、提前/条件/后续写、
异常、零轮/多轮、await/yield、数字member receiver及新分配身份。

规则157把同一首次完成store/全部观察包含证明用于已有loop进入程序。
有进入程序的LoopStmt在共同DFS中记录一个候选for词法生命周期，
初始化/condition/update投影观察解析到该owner，body保留实际子作用域。
只有未capture/escape的CompilerTemporary空绑定、首次直接赋值完成、
全部读写留在这个loop子树内，才可恢复`for (let binding = value; ...)`。
循环外/handler/finally旧值、RHS自读、真实local/cell/formal和capture保持。
这只缩短不可观察的私有存储语法生命周期，未恢复用户每轮capture。

共同ForDeclaration语法投影取进入程序可声明的后缀，支持任意数量的
不同绑定，全部保留mutable let；前序有序效果仍在原进入位置、原handler
内运行一次，随后打印带原label的for。不把前序效果包进首个RHS，以保持
原函数/class NamedEvaluation；所有原表达式、StmtId、SymbolId与anchor
均保留，canonical AST不变，不按样本/名字/PC/register/同块/距离识别。
进入程序中compound completion root、非声明效果交错与存储合并仍有
表示缺口，保留原表达式/存储，不是语言不变量或整函数拒绝。跨透明
block的进入程序继续复用原ownership，不增加固定block布局条件。
规则157没有合并SSA/phi存储或推测原变量名；完整风格验收仍开放。

共同BindingInitializers在已检查的canonical FunctionTree上恢复原位置的
`let/const value = expression`，只投影已有CompilerTemporary的空声明及
独立SymbolTarget赋值。它不合并SSA位置，不推断源码原来的const，不更名，
不移动或重复表达式，也不把原cell/formal/模块绑定改成私有不可变存储。
实际初始化容器提供词法归属和顺序支配；共同ownership census记录参数
默认值及全部statement/expression中的读取、赋值、update和class/closure
capture。目标的首次观察必须是该赋值完成，RHS自读或此前读取/写入不行；
有后续写入时保留let，否则使用私有const。异常、await/yield仍在原位置。

原DeclarationStmt以其原boundary上的空生成范围保留；原assignment
ExprId、RHS和StmtId的生成范围、所有anchor事件保持。NameContext仍为
同一SymbolId的实际名称，函数/class NamedEvaluation不因声明投影改变。
没有样本/名字、PC/register、CFG同块、邻接或固定复制/selection数匹配。
规则155用native block的DFS子树区间及每个SymbolId的观察位置上下界
证明全部读写留在初始化容器内，去掉空声明和赋值必须同容器的表示限制。
原空声明可以位于任意祖先容器；私有语法生命周期缩短，不移动表达式。
外层/兄弟catch或finally读写继续保留原undefined/旧值存储。每次循环
进入都先完成该直接赋值，且没有可观察capture，才有相同的私有语义。
这项作用域证明不依赖CFG同块、距离或树深度，不恢复用户每轮capture。
观察位置使用已有LoopSyntax/nullish投影的真实打印owner，而非仅使用
canonical AST容器；循环进入/条件/更新表达式及optional程序的读取在
共同owner作用域中计入。否则体内声明可能对for更新表达式不可见。
owner晚于原根也在遍历结束后解析，外层投影传播到其全部子节点；
native loop表达式内的nullish程序保持外层scope，arena重编号不改变结果。
规则156补齐保留的continuing body归属：LoopConditionSyntax.body指定
仍由LoopBody打印为语句的原发生点，进入该发生点时结束外层loop表达式
context，再应用体内自己的投影。原native词法作用域继续生效，所以体内
和后续分支中的私有初始化能由同一census证明。不按第几个arm、某种
声明/handler/操作组合或编译器布局选择；原条件、循环体、执行及来源不变。
循环退出后或for更新表达式仍要读取的原存储保持外层，class/cell/closure
捕获仍排除。未恢复实际用户for let、每轮capture或一般SSA变量合并。

Ruling：此次仅恢复私有结果声明，不把SSA carrier猜成用户let/const，
不改变可观察capture环境。嵌在调用参数中的保存、不能证明作用域包含的观察、
尚不可声明的loop/nullish表达式程序、部分未知区域保持canonical表示；这些是
初始化语法/生命周期尚未表示的缺口，不新增整函数拒绝。逐symbol CFG
活跃期/干涉与原变量归属仍需共同分析，不能以此关闭完整binding/style gate。
迭代ownership遍历和索引为O(statements+expressions+children+symbols+
class capture references)时间/预算化空间，无逐symbol或逐loop重扫。
项目自有实现，不添加运行时依赖；23项定向、独立行为与实际record证据
见status.md，不代替设备SDK、全套或RSS验收。

## 条件值的纯复制与引用归属（规则 153）

普通phase求值可按共同availability/storage lifetime证明，将首次phi读取
的ValueCopy归属给后续消费者。PhaseSelectionOperand不再另要求这次纯
transport是语句根；root/inline是表示，不能否定已经证明的相同输入及
执行次数。复制的纯语义、真实first UseId/result、canonical单次消费、
共同Prefix/Scope及handler/catch-copy义务继续保持。既有alias/copy链复用，
不按复制数量、寄存器、PC、块形状或样本选择恢复。

构建和新鲜校验共用该语义义务，保留原PhaseCallReference的callee/base
获取、所有条件参数的原顺序和独立TreeFlow/TreeOperands/来源证明。
callee在参数之前只求值一次，捕获其原函数与receiver；没有.call查找、
getter重放、合成IIFE或新宿主前提。普通/异常完整输出及原控制树保持。
一般无法表达为owned参数的retained Reference仍是表示缺口，未盲删
CallPlan的真实member/reference检查；条件值多观察等需原绑定表示。

三profile真实解码joint-call、不同formal/register分配、0/1/200/201
复制与1/2/3/200/201条件参数，以及实际Push callback/构造器配对另验。
这恢复普通函数覆盖；不能代替完整阶段一或真实平台SDK验收。

## 首次 phi 读取与存储生命周期（规则 149）

EvaluationLiveness的RetainedEvaluationLifetime把既有源码存储描述为typed
EvaluationStorageLifetime；HasRetainedEvaluationValue复用同一事实。
参数/receiver/self及phi/private snapshot的存储具有invocation lifetime，
raw catch parameter只具有handler lifetime。这不是准确的symbol lexical
owner查询，不能把native self/formal说成private body slot；实际scope
仍由BindingPlan/FunctionTree拥有。这个事实不替代SSA可用性、dominance、
写入时点或作用域证明，也不允许回放producer。

原phase表达式共同分析已经索引PhiCopies epoch，并验证唯一有效使用、
原始availability、no-write interval、效果区间与catch dispatch/staging。
首次ValueCopy读取若复用具有足够生命周期的原存储，现在可按这些事实
融合到consumer，不再因SSA输入一律增加私有snapshot。exact alias图
仍保存首次读取，后续COPY只传递其不可变结果；共同verifier独立检查
提议的inline owner，FunctionTree/scope/来源校验保持。

raw catch parameter的移读尚缺实际handler scope证据，继续materialize；
既有unique-fallthrough corridor及one-op phase block仍是旧表示边界，
本次不扩展这些fast path，也不把限制描述为语言/VM不变量。一般分支、
跨写入区间及native for binding仍需共同分析，而非新增布局匹配。
72个三profile解码变体、2088次独立行为及216个错误JS mutation覆盖
原throw、参数/返回身份与receiver；定向记录输出的snapshot实际减少，
不以该组件或complete统计代替阶段一body风格验收。

## 实际词法作用域中的全局读取（规则 143）

TreeGlobals不再把整函数所有局部名称合并为遮蔽证据。包含free global或
host capability的发布沿共同TreeStructure遍历，在真实表达式的active
scope查询原TreeScopeCheck spelling索引：兄弟块声明不能遮蔽当前读取，
当前/祖先scope声明即使尚未初始化也必须遮蔽。realm、Symbol与arguments
工厂用实际destination选定的名称走相同解析；外层record/import/parameter/
class/self/host检查保持。共同结构复验同时保证表达式ownership与scope
有效，不接受陈旧或跨destination的证明，也不删语义/来源/effect校验。

纯语法输出和发布义务仍有区别：未提供destination的结构检查不能证明
外部宿主绑定；有global的TreeGlobals调用必须有完整destination。48份
语法树行为与mutation证据验证本地解析，既有三profile解码global测试另验
ABC贯通。固定五ABC当前输出逐字不变，不能据此宣布更多record已验收。

## 原生 class 声明（规则 142）

共同printer可以把可写绑定的直接class初始化打印为`class C { ... }`，
前提是实际runtime name等于该绑定的打印名称，并且原ClassNames词法遍历
证明新增的immutable class-self环境不遮蔽任何真实引用。沿用
[ECMAScript 2024 ClassDefinitionEvaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-functions-and-classes.html#sec-runtime-semantics-classdefinitionevaluation)
与BindingClassDeclarationEvaluation；外层绑定仍可写，原创建/heritage/字段/
方法求值和TDZ时机不移动。const目的继续使用const initializer；同名可写
module/capture引用、heritage冲突、未知body和名称不匹配沿原表达式表示。

这只是既有AST的语法投影：使用原ClassExpr/DeclarationStmt及ExprId/StmtId，
类body、成员位置、捕获destination、derived super均走同一ClassCreation/
ClassPart。default export仍是原AssignmentExpression，不改为hoisted声明
或新增外层名称。不会基于opcode序列、PC/register、同块/邻接或样本选择。
复制/拆块产生的创建时点临时存储仍按原共同值流保存；未融合的alias是表示
缺口，不是语言禁止原生class，也不使源码新增拒绝。

三profile的54份实际解码模块、468组ESM行为与6个有效JS mutation覆盖
模块TDZ/初始化、可写外层绑定、同名constructor引用、Proxy/bound/null父类、
替代new.target、原throw/对象return及动态更换父类。const与原始表达式位置
另有树打印检查；名称分析的200/201/400/800规模和capture/heritage反例保留。
固定五ABC/六模式中54/68/68/62/78/78份源码表示改善，完整数量不变；
原结构gate、其余record独立验收及source spans的未完成范围仍需各自证明。

## Boolean 合流与透明转换（规则 141）

ValueKinds新增精确Boolean refinement，沿原sparse值流传播COPY、phi与循环
SCC。true/false及typed布尔运算的正常结果提供事实；混入null退回原
Boolean/null数值转换域，混入其他语言值或内部值继续按共同join弱化。
正常结果仍依赖真实输入证明，不能用Boolean结果提前认证未证明的输入环。
BooleanEvaluation复用这个事实，不新增复制链遍历、源码匹配或producer名单。

透明ToBoolean/VM谓词可以复用已有conditional或logical节点；两者都允许
CombinedOrigin。共同来源校验区分实际scalar predicate的执行表达式与整个
选择表达式的contextual branch标注。后者只能对应新鲜TreeFlow明确证明的
那个selection，不能覆盖前者；原predicate仍必须由其自己的表达式完整覆盖。
CombinedOrigin的成员、唯一语法owner与原始PC/来源继续核对，不能把任意
合并来源当成执行证明。getter次数、effect/catch边界、receiver和scope不变。

三profile真实解码fixture独立覆盖Boolean/null合流、复制拆块、复合条件、
getter变化与原throw，以及错误来源、交换arm、重复/合并getter反例。
这改善通用表达式组合；本轮固定五ABC／六模式源码与位置映射仍逐字相同，
完整数未增加，不代替其余record或原结构gate验收。证据见status.md。

## 直接函数／类的默认导出（规则 140）

ModuleDefaultExport的原slot／declaration／scope及完整family/class生命周期
证明继续负责移除wire-only默认哨兵的可观察绑定；直接FunctionExpr／ClassExpr
本身不再作为拒绝理由。FunctionExpr需要真实owned body和明确runtime name，
ClassExpr需要已有prepared bodies；partial、默认绑定后续读写及捕获仍不投影。

共同printer以typed DefaultInferredName表达目的名称default。原NativeName
根据实际函数名及self/arguments合同选择原生表达或原命名envelope；没有
名称证据不能推断default／空名称。ClassNames沿原class scope证明选择表示。
保持export default的expression grammar：function复用原表达式分组，class
加表达式括号，保留求值阶段创建和named class的内部scope，不变成hoisted
function declaration或增加外层class binding。AST及原创建／效果／来源不动。

实际name不等于default时保持原可观察名称及严格V1额外分配拒绝；不能为
输出简洁盲目合并class alias或删掉生命周期检查。三profile真实解码、6种
callable／4种名称／任意参数身份的独立ESM对照及hoisting／scope mutation、
缺失body／name／partial／capture和200/201/400族规模回归见status.md。
此表示能力不等同固定全部record的独立验收或源级const／type恢复。

## 模块声明后的分支／循环赋值（规则 139）

RecordTree仍由共同ControlPlan的根source序列决定native模块声明位置；
实际ModuleStoreConstant、module owner/slot、作用域、初始化和origin义务保持。
删除“声明必须在物理block 0才允许后续arm/loop写入”的表示限制。
每个模块槽保留实际首次声明OpId；需要处理根序列以外的写入时，对当前
正常ValueProgram运行一次共同VerifyValueFlow，复用其新鲜dominator索引。
同一块用真实operation order证明先完成声明，不同块用dominance证明所有
正常路径已完成声明；这两者是事件可用性查询，不是同块准入条件。

不移动初次store、RHS、后续assignment或效果，不改变ModuleAccess、binding
身份、名字、class/capture/TDZ证明。条件首次初始化、声明前写入与当前源树
不能表示的module lifetime仍明确拒绝完整输出；root-only native declaration
placement是实现边界，不是“语言禁止条件初始化”。这个normal-only桥不授权
exception/catch可用性。已有tree-flow/source scope检查重新核对具体声明
位置、操作数及原store来源，不能以该dominator结果代替它们。

每槽typed absence/OpId数组按实际capacity计入内存，共同availability scratch
及dominator peak保守计入原budget；不按槽或写入重走CFG。三profile的汇合/
loop、寄存器重分配及1/200/201/400/800纯split用实际解码、ESM结果、valid
JS mutations与提前初始化反例验收。此能力不恢复源级const/private/type。

## 逐参数保留真实 debug 名称（规则 138）

共同 ParameterOrigins 仍在原始 Before/Commit/Catch 图上观察 debug range 的
寄存器，经 SSA copy/phi agreement 与 SCC 上游命名优先级关联实际 ABI ordinal。
名字不证明存储、初始化、const、参数类型或默认值；默认签名仍由原来的独立
投影证明。新变化是 ParameterOffsets / RecoveredParameters 对每个 ordinal
使用 typed absence，不再因为另一个参数缺少证据而丢弃整个集合。

SourceTree 保留每个唯一、合法的 debug 名字；某 ordinal 的范围相互冲突后
不会被后面的范围复活；相同 spelling 的不同 formal 候选同时放弃，非法或
不完整字符串提示不污染其他名字。真实读取/file-change/resource 错误仍失败。
没有可观察范围时直接返回全 absent，避免重建无用途的 SSA。LegacyWriter
的完整集合及私有名字约定保持在它自己的 adapter；两个旧文本调用者只在
该完整结果上取得 string views。共同 syntax resolution 保持所有 formal 的
原 ordinal，并只为已恢复名字生成 NameId；其余沿现有 cell-name/合成命名。

NameReservations、family/module/global enclosure 和树的实际参数/capture/
绑定校验继续决定最终可用 spelling。不能用一个已恢复名字遮蔽 descendant
global/module，或把同名 cell 与可写 formal 合并；真实值/receiver、default
initializer、控制、效果、异常及 origin 对应保持。没有新的 opcode/PC/register
布局、同块、固定数量或样本匹配。源树来源是旧共同 SSA/SCC/命名算法，项目
自有实现，无新增依赖或第三方代码。

令 P 为 formal 数、D 为 debug observations、I 为指令数、V/E 为共同观察 SSA
节点/依赖、L 为最大名字长度。观察沿旧 indexed SSA/SCC 成本；新增逐 ordinal
合并 O(P+D)，名字去重 O(P log P * L)，额外空间 O(P+名字字符)。debug range
查询 O(D log I)，字符串读取仍逐项，vector/string 实际容量及终止字节计预算。
200/201/402/804 的缺失 ordinal 用例不需要按每个参数重新扫描 CFG；这不是
恢复完整进程 RSS/benchmark 的证据。

真实编码 fixture 覆盖稀疏、非法、重复 sibling、直线/拆块、named/plain cell、
global/module callee、延迟 closure、任意参数身份和错误 shadow mutation。
实际 ABC-only record 输出再读取 paired reference：NavPageMap 恢复
`(name, parent = null)`，通过注册的真实 factory 创建实际类后取得真实 method，
受控 framework/import dependencies 下验证同步/延迟 callback、receiver、
默认 arity、分支、getter/effect 和异常。这个方法验收不关闭整个 UI/platform
或全部 record gate。具体构建、18 项回归及六模式固定五输入证据见 status.md。

## 原生 receiver 存储的共同复用（规则 137）

EvaluationShape 用 typed ReceiverValue 区分当前调用的原生 receiver 与成功
super 初始化的 receiver。BindingPlan 只在共同求值计划已经要求保存结果时
复用这一不可变调用存储；原 super 根/eager occurrence、arguments、origin
和可能抛错的初始化事件全部保留，后续消费者使用当前 owner 的 ThisExpr。
VM derived entry 的 undefined 保持 ReceiverEntryBinding，不转成可抛错的
原生 this。COPY/alias 走原共同关系；phi/cycle、cell、exception staging 和
属性/getter 快照仍是独立存储，不能据 receiver 身份冻结对象内容。

TreeFlow 从真实根的 source capability 与 AST 重建 OpId-indexed receiver
事实，TreeOperands 独立核对每个原结果/消费者身份、Language 域、owner、
保存 occurrence、原始操作和实参。现有控制/availability/effect/exception
证明继续负责执行先后与次数。不能用“某处存在 super”、receiver 引用数、
同块、固定 PC/register 或 opcode 序列作为 initialized-this 的身份证明。
ABI 对 derived constructor 的物理入口读取数量不再等同于原生 this 的引用
数量：super 结果无需读取该入口。ABI census 在已验证树对应关系之上计数，
仍核对 frame、callable、owner 和原输入；错误入口→this 的 fresh mutation
继续被共同树语义拒绝。普通 callable 的原 census 检查保持。

DiscardedInvocationRead 的共同投影增加普通、非 arrow 的已初始化 this
直接语句读取；derived this 可能抛错，保留原语句。printer 与来源传输共享
零宽来源规则，静态字段输出沿该投影省略纯读，不再比较全 arena field 数与
body child 数。字段语法、原 provenance 和末尾 return 的义务仍保留。

新增事实数组 O(O) 空间、O(O+U) 检查；O/U 为 operation/operand 数量，沿用
scratch/work 计量，不逐 receiver 遍历 CFG。无新依赖、许可或公共 API；
语言依据为 ECMA-262 Function Environment Records/GetThisBinding/
BindThisValue 与 SuperCall，VM/profile 来源保持 release lock 中的原 adapters。
full corpus/RSS/benchmark 暂停，线性成本说明不替代峰值证据。

function_tree_test 覆盖 current/initialized、COPY、拆块、分支、成员 getter/
调用及错误消费者和删除初始化 mutation。真实 WidgetCard 两个 ABC record
先生成再读取 paired TS，执行实际 constructor/setInitiallyProvidedValue，
比较 direct/bound/Proxy current parent、foreign parent return、alternate
new.target、defaults、字段 descriptor 与中途任意 thrown-value 状态；额外
拒绝 receiver/参数/返回值 mutation。此层不覆盖完整 platform/render/storage
生命周期，也不证明 instance DefineField 与 pinned assignment 普遍等价。

## 原生 class 名称的共同作用域规划（规则 136）

ClassNames 是 printer 私有的语法计划，不改变 FunctionTree、原指令、效果/
异常位置、capture identity 或发布接口。先保留直接 identifier declaration/
assignment 已有的 NamedEvaluation；其他目的地只有在新增 class-self 环境
不会遮蔽任何实际 reference 时，才输出 `(class Name { ... })` 或相应 extends。
命名不安全、标识符不可表达或正文未知时，保留现有计算属性命名表示；这些
情况不额外拒绝已经可输出的 complete/partial AST。

语言依据是 ECMAScript ClassDefinitionEvaluation 的内部名称环境：它在
heritage 求值之前进入，heritage 中该名称尚处于 TDZ，方法/闭包则继承此
环境。因此不能只查看方法正文、只比较 runtime name，或将同名可写 module/
capture 替换为 immutable class self。AST 仍由既有值、作用域、捕获和来源
分析产生；此计划仅检查新增输出作用域的影响。实际 ValueCall 继续打印间接
调用，不能为了命名把间接 eval 改成直接 eval。

计划一次建立 owner/ClassTree 索引、类名 spelling 分组、expression incoming
表和 symbol storage depth。复用 exhaustive VisitExpressionChildren 遍历真实
表达式所有权；从根进入 class、heritage、constructor、native members、defined
accessors、静态 initializer 和实际 FunctionExpr 位置进入 descendants。ExprId
arena 顺序不决定词法范围。局部 parameter/self/catch/local 的真实声明可以
遮住新增名称；capture 沿 typed owner/symbol alias 找到实际存储，module alias/
global/显式 host capability 属于外部环境。读、赋值和 update 都参与检查。

每个 spelling 有 active class 栈，另有全部安全 candidate 的可删除链。
冲突 reference 或未知正文最多退役每个 candidate 一次；不逐 class 重扫
正文，也不复制每层的自由名称集合。设 F 为 function trees，C 为 class
creations，X 为 expression nodes，S 为 symbols，R 为 references：除实际
字符串比较字符成本外，O(X + (F+S)log(F+1) + (C+R)log(C+1)) 时间、
O(X+S+F+C) 空间。capture alias 记忆化，vector 按容量计费、几何增长，
临时与返回表均纳入 scratch/work；打印 lookup 和公开 PrintClassTree 的
规划成本也计入返回统计。全部遍历使用显式有界 worklist，沿用项目预算，
没有新依赖、授权标记或测试 API。标识符仍限于现有 ASCII 输出边界；这是
表示覆盖缺口，非语言不变量。

class_names_test 使用真实解码/准备的 constructor 与 accessor families，
额外词法 scope 夹具只验算法、不伪造 publication receipt。覆盖继承 TDZ、
反转 arena 顺序、外部/global/module/read/write、内部局部遮蔽、heritage
closure 的真实 capture、缺失正文、严格保留字、资源与工作限额，以及
200/201/400/800 密集同名嵌套的安全与冲突情况。实际 record_import_tree
继续检验外部可写同名绑定及 class-cell；两个 Logger 的完整行为、源码表示
和 WidgetCard extends 回归由独立 JS/paired TS 测试检查。父作用域/capture/
TDZ/effect/exception 义务均保留；descendant function 内 class 的组合缺口
仍由既有打印路径报告，不新增编译器布局匹配。

## 原生调用绑定的值复用（规则 135）

BindingPlan 对已需要保存的 ValueRestArguments / ValueFrameFunction 结果，
分别复用实际 rest formal / FunctionSelfBinding。这里是指令语义到已有源
存储的映射，不是根据 producer 名单、调用布局或样本选择的优化。COPY/MOV
和已检查的 phi identity 仍由 EvaluationPlan 的共同 alias 表处理；普通根、
嵌套 eager snapshot、跨块及分支使用同一映射，EvaluationPlan 不变。

rest formal 的分配一次、原实参标量不可读和移到入口不跨可观察效果的前提，
继续由既有 ProveRestOwnership / ABI 证明。self 的真实创建身份、原生不可变
self 或已检查 creation binding，继续由 callable/scope/creation 证明。
这些绑定只保存原对象身份；对象内容/属性仍可改变，getter、调用、异常和
receiver 仍按原共同流程检查。实际闭包可写存储仍是独立 cell，不合并成 formal。

共同树保留原操作的 SymbolExpr 和 origin，不再构造对该绑定的额外保存赋值。
TreeFlow 通过一次 source assignment/update census 排除对复用绑定的写入，
TreeOperands 再独立验证原操作必须读实际 rest formal 或 self；不能以错误
parameter、global 或同名 capture 替代。若将来引入可写 source formal，须重新
规划它与入口 SSA 值的存储关系，不能直接套用这一复用。getter/cell/module
快照、phi/cycle/exception staging 仍拥有独立存储。规则152允许numeric
update复用同一producer自己的私有结果快照；输入及其他producer不合并。

ABI census 的 rest 引用数包括原分配表达式和直接消费者，不再要求它恰好为
一次。保留原物理参数 operand 为零、一次已证明 rest 分配和 source writes 为
零；实际每个引用的身份由树对应校验承担，引用数量不是语言约束。

DiscardedInvocationRead 是 printer 与 FamilyEmission 共用的私有语法投影：
只有函数体中已初始化 parameter/self 的直接 ExpressionStmt 读取可省略。
local/cell/module/global 读取不受此规则影响，尤其不能省略 TDZ 或用户代码
效果。原 instruction/event 保持 ExprId/StmtId/origin，在原打印边界记录零宽
区间；来源传输检查两节点同位置及 owner 内边界，不能把所有空区间放行。
嵌套 eager 表达式的实际读取仍打印，保留该 occurrence 的原来源。

这是复用现有 SSA、共同绑定和已初始化环境绑定语义的纯读省略；没有新增
算法依赖或许可/版本前提。写入 census 是 O(X+S)，来源省略索引是 O(X+T)，
各追加有预算的线性表，不逐符号重扫表达式。X/S/T 是表达式/符号/语句数。
function_tree_test 覆盖分支、COPY、拆块、插入 getter、两种原生值和错误绑定/
formal write；file_rest_method_source_test 的真实 ABC 夹具继续覆盖三 profile、
宽/窄、leading/rest、寄存器移动及拒绝场景。两个实际 Logger record 验证直接
rest 表示及原数组身份/receiver/效果/异常。全进程 RSS 验证仍暂停，此成本
说明不替代 RSS 证据。

## 2. 部分输出是正常能力

允许在整体尚未成熟时输出已恢复片段，不因一个函数或子函数不支持而丢弃整份
文件的其他结果。函数前标记 INCOMPLETE，并在缺口处给出简短原因及可用原始 PC。
标记表示供阅读的部分反编译，不承诺语义等价或可执行；部分输出不能计为完整支持。

最小拟议表示复用现有错误枚举并增加：

```text
RecoveryIssue = (typed reason, optional original PC range)
UnrecoveredStmt = (RecoveryIssueId)
FunctionRecovery = (Complete | Incomplete, issues)
```

`UnrecoveredStmt` 是输出注释的缺口标记，没有可执行语义，不是任意源码字符串节点。
状态/问题表可以作为 FunctionTree 的附属结果；Complete 仅表示没有已知恢复缺口，
测试是否实际通过另行报告，不等同于发布证书或已证明等价。

实现边界：

- 能确定位置、控制归属和操作数的语句照常输出。缺少操作数或绑定时，扩大缺口
  到相关语句/区域；不造 undefined、return、throw 或空实现来假装恢复。
- 未恢复区域的值、效果、控制后继未知时，不把前后片段拼成确定的顺序，也不
  将后续依赖语句当正常代码继续打印。保留可定位区域，必要时收缩到已恢复前缀。
- 未知控制关系中的独立片段如需展示，只作注明位置的注释片段，不伪造 AST 嵌套。
- 子函数不完整时，在子函数前标记，包含它的函数/record 同步保持不完整；其他
  已恢复成员继续输出。签名本身未知时也明确标出，不凭空构造合法 callable。
- 部分输出作为整体仅做阅读/结构检查，不作为整个函数/record 的等价执行验收。
  其中已完整准备的成员可在受控环境中隔离做定向行为对照；不能调用缺口成员，
  也不能把这些局部结果计为 record、构造器或平台验收。完整测试函数仍对照
  返回值、异常、效果和捕获行为。
- 损坏节点 ID、内部不变量失败、无法可靠解码的输入不冒充普通能力缺口。停止
  受影响部分，保留已有可靠结果和错误信息；不能捕获所有错误后宣称部分恢复成功。

## 3. 保留的正确性工作与暂缓的 DFX

当前仍做：值可用性、phi copy 放置、效果求值顺序、handler 范围、cell 动态实例、
finally completion、await/yield 恢复语义，以及与正在开发功能直接相关的检查和
定向行为测试。无法可靠恢复就标记缺口，不用增加证明设施来阻止其他片段输出。
打印器保留索引/节点结构、字面量转义和写入失败处理，避免崩溃及损坏输出。

暂缓新增：预算逐容器计费、work 计数、预算失败注入、全进程 RSS/基准、通用证明
封装、不可变发布 owner、receipt 链路扩展、全面 origin census/SourceMap 审计。
已有检查、预算和映射先保留并复用，不批量删除，也不以新增 DFX 配套作为功能交付
前置条件。独立通用区域验证器后移；功能必需的控制/值/效果检查随对应恢复实现。

按用户 2026-09-28 的明确要求，默认源码产出不再配置 work 计数阈值：语义、旧
方法输出和派生构造器路径使用计数器完整范围，函数展开不得分割这一默认额度。
work 统计和调用方显式传入有限额度的底层兼容接口保留，但默认生产输出不能再因
原来的 100 万/1 亿 work 配额拒绝源码；这不解除内存、输入安全或写入错误检查。

保留有界算法、取消能力和现有资源保护；不引入明显平方扫描或无界任务。进程
1,000,000,000 字节仍是长期约束，本阶段暂停补强和实测，不宣称已经达标。

## 4. 交付顺序与验收

2026-10-06 用户调整：完成当前 `?.` 调用修复后，先支持阶段一实际
`INCOMPLETE / UNRECOVERED` 中缺失的反编译功能，再做 optional chain 等
表示细节优化。部分输出仍为正常能力，但完善标记和保留片段不能替代
将不完整函数、类及 record 恢复为完整源码及其独立语义/表示验收。

先交付共同 FunctionTree/printer 的部分输出，再贯通循环/catch，随后外层跳转和
异常闭包、finally、await、generator、async generator/yield*。图视图和 RegionPlan
只建设下一项功能需要的部分，不等待通用框架或全部 DFX 完备。

每项报告已恢复行为、实际定向测试、剩余缺口；部分输出可独立验收其标记和保留
片段，但不能冒充该控制组合已经完整支持。全 ISA、字段/全局/签名/函数体整合及
整份 record 的最终目标不变。演进任务见
[C00–C09 计划](../../superpowers/plans/2026-09-28-unified-control-regions.md)。

## 原生空值语法的表示（规则 104、105、107、145、146、147）

PlanNullishSyntax在已经检查的FunctionTree上解释null、undefined、other
三个语言值域，证明nullish路径返回undefined、其他路径恰好执行同一个
MemberExpr。纯谓词按typed SymbolId/ThisExpr.owner关联稳定读取，支持
严格比较、NOT、AND/OR及条件组合，不按两个guard、opcode序列、寄存器、
块布局、源码名字或样本选择。效果、异常与所有权仍由原贯通分析负责；
全局getter或不同binding不能凭同样拼写获得稳定身份。

共同printer用原MemberExpr的base/key输出?.name或?.[key]。外部member
与call通过括号结束本次optional chain；value-call沿用间接调用表示，不能
因成员文本改变this/direct-eval语义。nullish路径不计算key、不读取getter；
非nullish路径仍保留原key转换、receiver和异常。依据
[ECMA-262 2024 Optional Chains](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-optional-chains)。

规则145以原MemberExpr.base及CallExpr.callee的共同依赖调度，逐节点保存
member path摘要，解除terminal member的直接base必须稳定的表示限制。
typed投影保留首个guarded access、terminal member及原形成base，迭代
printer在同一次chain中输出x?.a.b／x?.a[key]／x?.a.b(args)。后续member
必须保留原TypeError，不能加?.或中途括号；key/getter/参数及callee receiver
保持原执行次序和次数。所有保留member仍有独立非零range；省略谓词／读
仍沿共同位置计划落在原base.end。没有逐候选chain重走、额外AST或文本
匹配。分离形成、一般alias与跨reference整体chain
仍属表示缺口；未投影时继续输出原完整条件，不能拒绝原已恢复函数。

规则147将同一摘要扩展为postfix path：MemberExpr.base与CallExpr.callee
自底向上传播首个稳定reference和guarded access，支持成员与调用交替的
`x?.f().a`、`fn?.().a`、`x?.f()().g()`。首个access可以是成员或值调用；
后续所有链接仍mandatory。原CallExpr.arguments与computed key不重建、
不移动、不重复，callee先于参数，原member receiver保持。调用返回值是
非Reference，继续值调用保留undefined receiver；传入原生eval也必须保持
间接eval。原值调用若以MemberExpr为callee，必须保留原detached receiver；
本次没有相应native chain表示，继续原conditional与`(0, member)(args)`。
这是Reference语义义务及表示缺口，不能增加same-block等第二准入条件。

共同迭代PostfixSpine打印原节点，每个member/call仍有正范围；省略guard
沿原base.end标注。AST、ValueProgram、control/evaluation/exception证明
均不变。路径摘要O(V+E)，辅助空间O(V+E)，没有逐候选重新走链；printer
按实际输出迭代。任意arena顺序、200/201/402及三profile复制/拆块贯通
和独立行为证据见status.md。不同reference、分离形成或未融合alias仍保留
原语法；本项不宣称这些整体chain或所有record高层表示已验收。

规则146增加丢弃结果的语句观察：ExpressionStmt保留原效果，Block按原
执行顺序组合，If用相同三域predicate/formation选择摘要；独立Kahn队列
处理任意语句arena顺序。nil/undefined无效果、other保留同一原member/call
且形成顺序一致，复用原OptionalMemberSyntax/OptionalCallSyntax输出?.语句。
值调用仍是间接调用；void观察不读取返回对象或then，不把返回值传到调用者。

声明、abrupt completion、loop、handler、debugger/gap及独立额外效果没有
此摘要，保留原语句。opaque effect之后的reference域依赖guard不沿用旧值；
foreign binding不能抹去scope/TDZ读取。多效果和live结果汇合写入需要共同
sequence/value-flow扩展，是表示缺口而非语言约束。原If根保留native语句
range，省略statement/expression/property及block anchor落在原base.end；
serializer的statement投影显式标记projection_kind:statement。所有原instruction
和retained expression identity继续核对，不造新源码owner或虚假非零range。

不改FunctionTree、CFG、operand或原instruction来源。被省略的测试与原
分支节点在已打印base.end、原生?.之前保留零宽事件，位置序列化标记
optional_access及projection root。纯条件证明永不执行的opaque arm，也
沿完整AST所有权保留其调用/聚合子节点事件；不捏造有长度的源码片段。
printer、family emission与serializer使用同一计划，错误仍保留真实分类。

规则107进一步解释AssignmentExpr的语言语义：赋值表达式返回写入同一
SymbolId的RHS值，原整个assignment occurrence可以成为native base。
按null/undefined/other各路径传播reference formation、先前读取与执行
顺序，支持严格比较两种操作数方向、NOT、AND/OR、条件与Sequence组合。
这不是匹配“assignment后两个guard”的局部语法/字节码模板；RHS可包含
任意原有call/getter/复合效果，全部随原赋值保留，不按producer种类准入。
依据[ECMA-262 2024 Assignment Evaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-assignment-operators-runtime-semantics-evaluation)。

每条可能执行路径必须保留同一个原形成表达式，不能将其提前到旧值读取
之前或丢掉另一次写入，也不能从只在部分路径执行的保存中制造必执行base。
这是当前以一个原ExprId表示native base的能力边界，不是语言禁止多个
赋值；未能表示的情况继续打印原条件，不拒绝其完整函数或虚构源语义。
独立、分离的多次形成效果与一般alias transport仍需共同表示扩展。

OptionalMemberSyntax保留原member/key并显式指定已证明的base；原Symbol
base读取与其他消除的guard继续在保存表达式的end记录零宽来源。赋值本身
及任意RHS子树保持实际非零范围，nullish路径不计算key/getter。原AST、
control、operand、instruction origin、scope和exception证明保持不变。
后续规则127贯通下述原生optional call；整条链合并及未打印子函数owner
仍未完成，不能因为不可达分支伪造family发布或整份阶段一验收。

规则127补充：同一 null/undefined/other 抽象解释现在承载原生 optional
调用。nullish 路径必须返回 undefined，非 nullish 路径保留实际 CallExpr；
成员调用的真实 MemberExpr.base 必须等于受检 reference，值调用保留
实际 stored callable 身份和间接 eval。原参数及计算 key 的 occurrence
在非 nullish 路径按原顺序打印，已有 assignment formation 只保留原
求值一次；不会从相同拼写取得 receiver，也不会把条件之外的后续调用
吸收到短路范围。依据
[ECMA-262 2024 Optional Chains](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-optional-chains)。

OptionalCallSyntax 保留原 call、member 和 base；原 AST、CFG、异常范围、
参数与来源不变。共同 printer/事件输出/序列化使用同一个计划；被省略
的 guards 和被 formation 替代的纯 base 读取在 base.end 记录零宽事件，
member、call、计算 key 与参数保留实际区间。每个候选增加常数工作，
复用既有 O(N) arena 队列及 O(T log T) 文本索引；无逐候选子树回放、
新依赖或专项 writer。更长链组合、保存的成员 callable 与 receiver 的
联合 optional 调用等表示缺口仍开放；按当前优先级后移。

2026-11-03 补充（`o.m?.(...)`，保存的成员 callable 与 receiver 的联合 optional 调用）：
成员读取若是 predicate snapshot，且除调用的 callee 之外只被纯 null/undefined
比较观察，CallPlan 记为 guarded `MemberCall`，树中为 `CallReference::kGuardedMember`：
callee 是快照符号 `$v`，receiver 是该读取自己的 base（同一 SSA 身份、只求值一次，
校验器单独证明并把被抑制的 receiver occurrence 记到快照的 MemberExpr.base）。
它没有独立语法：只有 nullish 投影能打印它。只要 optional 访问点是 guarded 调用，
无论投影是 OptionalCall 还是后续成员/调用链，base 都换成 formation `($v = o.m)`
里的 MemberExpr，于是打印出 `o.m?.(a)`、`o.m?.(a).x`、`o.m?.(a)(1)`，赋值从不
物化。规划结束后，`$v` 的每次读取都必须属于被省略的 guard/callee，否则整个函数
拒绝；未投影的 guarded 调用在 printer 中拒绝。super/this 的读取同样保留原 Reference
（`super.n?.(a)` 的 this 不变）。依据
[ECMA-262 2024 Optional Chains](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-optional-chains)：
OptionalChain 的 `?.Arguments` 以 baseReference 求 thisValue。

剩余：phased 流（async/try）中这类读取是 root 临时值而不是 predicate snapshot，
仍然拒绝；`o.m?.(a)?.b` 这种二次可选仍拒绝；未使用的 `let $v;` 声明暂时保留。

规则105将同一计划扩展为typed OptionalMemberSyntax/NullishFallbackSyntax
投影。两个nullish域返回同一fallback、其他域返回原稳定值时，使用现有
LogicalExpr kNullish打印value ?? fallback；不改变原AST或控制结构。
fallback是保留的原子树，可包含call、member、sequence及另一binding的
条件。它只在nullish路径执行，原getter、调用receiver、转换及异常仍由
原树负责；外部value-call沿用间接调用，??与&&/||混合遵守原生括号规则。
依据[ECMA-262 2024 Binary Logical Operators](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-binary-logical-operators-runtime-semantics-evaluation)。

fallback结果相等依据原ExprId、typed稳定身份或literal值；UTF-16字符串
先按内容排序规范化TextId，重复literal池编号不成为准入条件。false与0、
正负零及不同字符串不合并，effectful的不同执行occurrence不凭文本相似
合并。其他binding的谓词即使两支同值也必须保留，不能丢掉TDZ异常；
最终truth已知也不能使实际执行过的其他绑定读取获得纯guard资格。

省略节点及属性继续在原value.end记录零宽事件，serializer标记
nullish_fallback和projection；family emission与printer共用同一计划。
规则107使同一ordered formation也成为??的保留value；fallback仍是原
子树。独立副作用fallback occurrence的合并与一般alias transport保持缺口。

规则106在ABC/SSA层复用ProjectSelectionLogicals恢复已证明retained值的
原生??。四域（null/undefined/其他假值/其他真值）方程解释原严格比较、
NOT和truthiness；原first UseId、snapshot assignment、phi/control/effect/
exception与来源保持。效果读取的保存位置作为LogicalExpr.left进入共同
树及printer，不通过语法匹配assignment推断单次执行。
例如原已保存getter的展开式恢复为($value = object.property) ?? fallback；
fallback仍只在nullish路径执行，其他使用仍读取同一个保存值。

fresh TreeFlow证明后，operand不再重复要求unary/copy/branch producer
名单；原保存身份和selected edge等义务照常核对。复制、纯块拆分、反向
比较和任意重复guard不用新增匹配分支。PlanNullishSyntax的其他effectful
alias、optional member/call/整链与未打印child owner缺口保持。
条件之间的statement-only前缀仍是共同FunctionTree构建缺口，debugger
反例没有完整源码或行为通过，不能用忽略语句来扩大原生逻辑表示。

## 原生函数尾部完成的表示（规则 100、103）

共同 printer 可将实际 function body 最后一个直接子语句的 bare return 或
typed undefined literal return 表示为自然结束；FunctionTree、原指令来源和
控制计划保持完整。更早/嵌套 return、变量读取、复合表达式、call、await/yield
及 finally 中的 return 不在这个语法投影范围内。

规则103的 ImplicitTailCompletion 还允许 base/derived constructor 的实际
body尾部直接返回自身 ThisExpr，通过原生构造完成自然结束。当前实例身份
不变；derived this未初始化时，原生完成的GetThisBinding仍抛出ReferenceError。
不能移除try/catch/finally中的this读取，否则可能把异常移出原保护范围。
普通function/method的receiver返回、别名、属性读取、call和sequence均保留。
语法尾部是这个安全投影的边界，不是ABC恢复的块布局准入条件；还没有为
嵌套控制中的等价完成建立通用消除证明。依据
[ECMA-262 2024 Construct](https://tc39.es/ecma262/2024/multipage/ordinary-and-exotic-objects-behaviours.html#sec-ecmascript-function-objects-construct-argumentslist-newtarget)。

async generator 的有操作数 return 隐含 Await，连 undefined literal 也必须
保留，避免改变完成通知相对其他微任务的顺序。此区别来自语言语义，不是
按样本/编译器布局设置的准入条件。见
[ReturnStatement evaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-statements-and-declarations.html#sec-return-statement-runtime-semantics-evaluation)。

省略的原 return/字面量或receiver在结束 block 前保留共同零宽位置，序列化标记
tail_completion；module root 沿用 module_completion，位置在 module owner
末尾。位置消费方核对实际 body、owner 及前一个 sibling 的范围，不把这些
事件当作无来源节点或捏造有长度的源码片段。静态字段和隐式构造器原投影
保持独立位置约定。

## 类成员的输入证明缺口（规则 64）

`ClassTree` 的 wire-order 成员槽现为有类型的 optional PreparedFamily。
显式 AllowPartial 下，只有原成员根的 normal SemanticProofFailure 或 phased
ExceptionInputFailure 的 kInternalValue 可产生 `ClassMemberOmission`。
真正的 ClassTreeContext 仍从同一文件、profile、角色和 literal occurrence 解析；
它不是一个代替输入证明的 FunctionTree。正文未恢复时，从已验证的创建点保留静态或原型位置、方法种类、属性名和
函数 length。动态键只标明 computed。缺口写成单行注释，属性名按字符串字面量
转义。函数 length 不提供默认值、rest 或参数名。

`DraftPrepared` 独立检查每个缺失槽与 omission 的顺序、身份、原始创建 PC、
property、site 及类型化原因。`BodiesPrepared` 对任何 omission 返回 false；
phased parent 独立性和完整 default-export 移动仍拒绝该类。原 record 草稿和
共同 printer 可保留其他完整成员，输出 INCOMPLETE class 与逐个 UNRECOVERED
注释，并将 incomplete 传到 parent/record。缺失成员不获得伪造的函数位置表。

完整 family-write 扫描继续把整个实际 class creation 作为原有 class barrier；
它只核对该 barrier 的覆盖，不因此证明缺失成员的内部写入或执行许可。
缺失的成员没有 body、ABI 或 complete receipt。失败子函数、后续 tree/family
证明、损坏解码/analysis identity、资源/工作限额和构造器/initializer 失败仍
按原失败路径处理，不能用 catch-all 错误转换制造部分成功。

Phased 输入失败现保留原 ExceptionInputFailure，而非压扁为 kValues；暂停/恢复
归一化后的 PC 映射回原指令。正常/异常分析及 file/family 准备层保留可计费的
失败工作/分配，类恢复在继续前扣除这些保守费用。ordered omission 扫描与
两倍容量增长为线性；printer 使用固定数字缓冲，不复制整图或扫描所有成员找
每个缺口。200/201 个成员测试覆盖顺序、完整模式拒绝、缺失/错配声明和损坏输入。

阶段一 WindowUtil record7618 的 8620/8539/8431 仍分别缺输入证明，在该共同
路径下保留其他成员和完整 WindowInfo 构造器/字段。setUIContext、
setSystemBarEnabled 及后者 callback 的配对对照只检验这些恢复出的完整成员；
不构造不完整类、不调用缺失方法，也不声称该 record 或 HarmonyOS API 已验收。

## 父级模块初始化进入异常函数（规则 65）

共同 `FunctionInput::IsCreatorOf` 校验同一文件身份/record、真实可达创建位置、PC
和类型化创建操作，normal 与 phased reader 复用该接口。FilePhasedFunction
只在 Conditional 模式接收 ParentModuleInput；创建前的持久模块成员集合和原
store witness 保留在拥有者中。集合只表示初始化，不保存或冻结模块值。

未带 Hole guard 的本地读取进入已存在的 ProveExceptionModules initialized
路径。ExceptionInputProof 保留拥有者的不可变 load-premise span，PhasedBody
拥有其 move-stable arena；独立 importer 重新检查这些原坐标。带 guard 的读取
仍走原成对证明，没有把后续 guard 删除。源码别名、属性 getter 和后续读取仍
是同一实时模块绑定。

共同 ModuleGuards/ModuleEvaluation 接受 Initialized 单事件，独立检查真实
Before/Commit 和 SSA result origin；PhaseCorridors 计一次原事件，catch copies
保持原位置，不为不存在的 guard 制造事件或搬移异常快照。family-write 校验在
外层类根或真实 normal-parent 创建边再次核对初始化集合、读取槽和原 store 的
Language 域。无创建证明、闭合模式、晚写入、缺失 premise、ownerless publication
和限额拒绝保留。

文件内真实 class/member 读取覆盖创建前/后的区别、1/200/201 次读取、丢失
premise 与 guard-plan 声明、工作预算。真实 WindowUtil method8539 已恢复；
配对测试分开转换 enum 与类正文以保留 ABC 实际执行的 enum 属性读取，验证
setter/receiver、enum getter、条件分支和异常。两个数值缺口仍然存在，不能以
该成员或 Node 对照宣称整个 record 或平台语义验收完成。

## 已初始化词法守卫的异常快照（语料回路 第 1 轮 · C10）

1. **共因。** `f1528` 的 `TransferAttr`（record `1744719`）在方法
   `1747184` 的首次绑定初始化投影中失败。原始守卫 `OpId 526`
   依赖已初始化的词法读取 `OpId 524`。守卫已在原始异常路由中被排除，
   快照校验却把更早的源码读取当作其抛出点。要求较晚的快照赋值支配
   实际读取，导致投影拒绝。修复前，定向测试的同一受保护读取也因这条
   支配条件失败。
2. **相邻路径。** 转发的异常路由已检查守卫排除和目的 handler。普通 catch
   快照现在同样使用已解析的排除。实际词法读取仍可能有自己的异常边。
   同一临时槽上的真实抛出仍需独立验证，测试覆盖该边与已排除守卫并存的情形。
3. **适用条件。** 当前投影中仍能找到同一词法单元的读取、同一异常目的地，
   且读取的异常上下文没有新增 finalizer。定向测试覆盖排除缺失、读取位置
   被替换、异常去向改变和真实异常边共用快照四个反例。读取替换导致 catch
   值证明撤销的既有测试也继续通过。
4. **共同机制。** `ProjectOriginal` 拥有值依赖型异常路由，
   `VerifyExceptionStageRecovery` 在已有的每操作排除索引中同时消费
   数值转换与词法守卫排除。无需增加图、求解或路径扫描。分配给真实抛出
   的快照继续使用原支配及到达定义证明。

[异常快照回归](../../../tests/unit/source/exception_result_recovery_test.cc) ·
[异常排除后的值域回归](../../../tests/unit/source/recovery_projection_test.cc)

## 标号块内可选成员调用的实参前置效果（语料回路 第 1 轮 · C10）

1. **共因。** 守卫快照问题修复后，`TransferAttr` 的方法 `1747184` 进入
   TokenOutput。树把一次成员读取、两个提前离开标号块的判空分支和后续调用
   放在同一控制区域。区域证明已找到这次调用，但没有把其中的前置效果交给
   可选语法的效果检查。同一布局的定向夹具在修复前也没有获得语法投影。
2. **相邻路径。** 内嵌条件分支已将仅在非空路径执行的前置效果放进第一个
   实参。新变体验证跨空块包装的一项和多项前置效果。现有嵌套条件、循环
   延续和可选后缀继续通过。改写调用快照以及前置效果没有实参位置的情况
   仍拒绝。其它提前退出表示须有各自的区域与延续证明。
3. **适用条件。** 已验证的控制区域须保留同一成员读取和接收者，且前置
   效果仅在非空路径执行。使用现有词法写索引确认标号范围内的快照只在
   形成时写入。行为对照验证 `null`、`undefined`、可调用与不可调用值，
   覆盖 getter、前置效果、实参、调用的顺序及任一步抛出的情况。
4. **共同机制。** `PlanForwardGuards` 将已有区域的分支含义和标号范围
   交给 `ChooseStatement`。同一个效果放置和接收者证明服务于内嵌与
   跨语句情形，沿用现有语句图和词法索引。独立动态样本的整条源码通过
   语法检查，运行行为只在行为夹具上做了对照。

[可选语法回归](../../../tests/unit/source/optional_composition_test.cc) ·
[Node 行为对照](../../../tests/integration/optional_composition_effects.mjs)

## 无环境观察的异常弹栈与可选调用的共同收尾（语料回路 第 1 轮 · C10）

1. **共因。** PhotoBrowser `TransferAttr` 的方法 `1746043` 在原 PC 8328
   的 catch 合流有 30 条到达边。27 条保留局部帧，其余三条已弹出该帧，
   包括一条不抛出的比较边和两条真实的关闭失败边。catch 后只有一次
   `poplexenv`，后续 62 个相位没有词法访问、创建、暂停或其它环境观察。
   旧证明只数方法内的帧。创建者 `1745400` 的 PC 313 在原环境索引中已
   有一层实际局部帧，闭包进入时会捕获它。定向夹具以相同的不足一层条件
   复现原拒绝。
2. **相邻路径。** 直接调用的独立入口仍需要方法自身的局部帧证明。普通闭包
   可复用已验证创建点的帧下界，被前序弹栈消耗的帧从该下界扣除。夹具覆盖
   两条深度不同的异常到达、入口已弹栈、剩余帧不足、后续读槽和循环重复
   弹栈。`AIXDecisionCloudFeatureAction.doAction` 的关闭后读槽越界仍被拒绝。
3. **适用条件。** 只在所有后续路径都没有环境观察、每条到达边都足够弹栈时
   忽略帧身份。值环境的独立回放使用同一下界，移除创建证明后仍拒绝。
   `TransferAttr` 通过该检查后还有一项语法义务。三条可选调用路径各有一组
   有序的词法写回。共同写回前要有相同的正常续接及同一词法作用域。
   逐次比较目标绑定和当前读取的值身份，保留真实调用的异常优先级。
   改写任一条路径的来源值会撤销这个语法投影。
4. **共同机制。** 普通闭包的创建解析向现有环境需求分析传递帧下界，
   使用同一已建索引和原有弹栈预算，保留全部异常边。可选调用把可证明
   相等的写回接到现有的效果序列中，在调用正常完成或短路后执行。
   两处都沿用原图和验证器。尚未核验只从更远祖先取得帧下界的创建路径，
   以及具有不同特殊捕获语义的创建入口。行为执行对照覆盖测试夹具，
   真实应用记录验证至完整源码、原始 PC 对应与语法检查。

[环境回归](../../../tests/unit/analysis/phased_environment_test.cc) ·
[帧槽越界回归](../../../tests/integration/big_close_frame_slot.mjs) ·
[可选调用行为对照](../../../tests/integration/optional_composition_effects.mjs)


## Generator RETURN 的显式清理退出（规则 101）

恢复保留调用者 RETURN payload 的清理路径时，不再要求原终止语句只处于
尾部 Block/If 链。共同 FunctionTree 的 BlockStmt 可携带 LabelId，BreakStmt
可退出真实祖先 block；ContinueStmt 仍只接受循环。标签分配、语法校验和
printer 共用这些类型，不按 opcode、样本或局部图形状选择表示。

原 preserving ReturnStmt 保留在清理外的 NEXT 审核路径。清理中原终止位置
放置指向该清理 block 的 break，正常退出 finalizer 后保留原 pending RETURN；
中间 finally 的返回或抛出仍能替换它。原终止的 operand/origin 不删除，不读取
或制造调用者 payload。逆投影核对实际 break 的所有权、目标、标签及 origin，
恢复原序列交给既有 SSA/control/operand 检查；源码事件沿用原 instruction
origin，不宣称新增一条 VM 指令。

RETURN arm 从原 resume adapter 的 fallthrough 事实与共同 TreeFlow 的分支
polarity 映射，不能把 native If 的 alternate 当作固定 RETURN arm。一次
迭代 Euler 遍历为实际 AST 的 Block/If/Try/Loop 所有权建立区间；查询包含
关系不宣称循环或 try 是可透明穿过的尾部。

现有 yield/guard 包装投影仍要求同一源码序列、yield 在 guard 之前；空 RETURN
arm 后的 following-sequence 放置仍是已有实现边界。它们不是语言不变量，
本轮没有扩大匹配，也没有宣称任意协程控制布局都已恢复。402 返回选择的
默认 64MiB 累计准入仍有资源缺口；budget 平台/峰值验证继续暂缓。

## 普通流 cell 初始化与捕获路径（规则 102）

普通无环流的 LocalAccessPlan 收集每个实际 cell 的全部初始化 store，
先证明 allocation 支配 store，再以 store 的支配子树建立互不重叠的区域。
读取和创建点共用 InitializationBefore 查询；跨块执行先后来自支配关系，
仅同块使用原 instruction 顺序。多个兄弟分支可各有初始化区域，不能按
物理扫描的第一个 store 定义整个 cell 的支持域。

这些事实只证明初始化，不转发或冻结某个 store 的值。所有原始 store
仍须通过 Language 域检查。分支汇合处没有共同支配 store 时，尚需独立的
所有路径初始化证明；当前区域接口不能据两个兄弟 store 授予该事实。

未证明只读的捕获沿真实正常前驱传播，创建点查询其所有到达路径上的
暴露状态；兄弟分支或 fresh allocation 之前的捕获不是当前环境的暴露。
rank 是 DAG 分析坐标，不能替代路径或支配证明。Defined guard 也以实际
block 所有权和支配区间查询，同块才要求 guard 先于 creation。

真实循环仍保留 fresh 同块 allocation/store/read 的已有实现限制，异常
和重复激活需要对应的生命周期转移。已有 deferred/module prefix 接口
保持，未扩大其局部布局条件，也未改变数值和父级构造语义合同。

## 普通决策中的条件语句前缀（规则 108）

共同 ControlDecision 仍拥有原来的条件路径、共享分支和最终 fallback。
当普通 EvaluationPlan 将路径内操作保留为语句根时，FunctionTree 以一个
块内私有条件变量保存原谓词，使用同层的连续 if 执行后续前缀及下一谓词，
最后按保存条件进入共享分支或 fallback。条件为真后，余下前缀都不执行；
共享分支只构建一次。纯表达式路径继续使用原来的 native logical 表示。

属性读取、普通根表达式、debugger、原 copy/jump 锚点都通过共同语句构建；
不根据 debugger、样本名、固定 guard 数量、寄存器分配或块布局选择恢复。
私有变量具有独立块作用域及 BindingOrigin，不对应输入 ABI/寄存器/cell。
原始操作、控制边、求值计划及 instruction provenance 不改变。

独立 TreeFlow 从真实 AST 的声明、原谓词赋值、每个条件前缀和分支归属
重建语义；核对极性、执行顺序、保存身份与私有变量的全部访问。不得将
私有变量用于其他读写、数值更新或捕获。StatementDecision 的 AST 结构
检查证明生成代码的语义，不是按输入图形状进行准入。现有边 copy、词法
作用域及异常归属义务仍保留。异常相位中的 statement-only 前缀尚未接入
这一表示；原 phased 表达式/逗号路径继续保留，不能删除 catch staging。

语句 staging 为同层 if，避免将长条件链转成深度随输入增长的嵌套语句。
实际 decoded 用例覆盖三 profile、1/200/201/402、纯副作用前缀、debugger、
寄存器 copy、纯块拆分及反向比较；输出完整函数后再验证行为。


## 规则148：已验证循环的原生条件投影

共同LoopStmt仍是控制/求值/作用域/原始指令校验的规范树。新增内部
LoopSyntax在该树上做一次statement postorder完成摘要；printer查询摘要，
不读取CFG、opcode、样本名或printed text。ExpressionStmt保留完整ExprId，
Block按正常完成串联，If保留原predicate并按实际分支选择，Break的目标
沿用原StmtId。只有当前loop的退出被投影成false，正常完成投影成true；
保留原callee/reference、参数、phi复制、await/yield、原效果和异常发生点。
不同退出owner、return/continue/try/declaration/gap等不能混作Boolean结果。

表示使用comma的原序求值、AND的短路和conditional的分支选择，原条件的
Boolean polarity由既有BooleanOperand统一打印，不能把关系比较盲目取补。
纯break/空块省略只在无效果literal摘要成立时进行；其stmt/anchor保留零宽
位置。实际expression及branch仍有原来源ID和生成区间。支持嵌套判断、
任意表达式前缀和透明块，arena倒序不改变结果，没有固定guard/copy数量。
一个continuing arm若需要语句表示，仍作为原block在while body中执行，
scope和finally/continue目标保持；不复制body或跨保护区域重新放置效果。

当前guard表达式不能携带lexical declaration/label/try/return/continue。
跨过的block必须没有binding且不拥有label，这保护名称解析、TDZ、每轮
环境和target，并是当前表示能力的保守边界，不是JS/VM禁止这种循环。
block内有稍后声明时也保持原canonical loop，不能仅看prefix没有声明。
for initializer/update、loop-carried SSA合并和每轮捕获的native binding
还需共同evaluation/lifetime/loop transition分析；不能以本投影关闭风格gate。

依据是固定[ECMA-262 2024 WhileLoopEvaluation 14.7.3.2](https://tc39.es/ecma262/2024/multipage/ecmascript-language-statements-and-declarations.html#sec-while-statement-runtime-semantics-whileloopevaluation)
及[comma 13.16.1、logical/conditional的syntax-directed evaluation](https://tc39.es/ecma262/2024/multipage/ecmascript-language-expressions.html#sec-comma-operator-runtime-semantics-evaluation)。
这里实现的是原语义的组合摘要，没有引入外部代码/依赖或新许可要求。
statement children复用原StatementChild入口，nullish与loop计划共享遍历。
时间/存储为O(statements + children + symbols + scopes)，循环prefix属于不同
body，不重复扫描子树；scratch/output计入原SemanticBudget，资源/工作耗尽
保持typed error。200/201/400/800规模与arena重排只作定向算法证据，未恢复
全语料RSS/benchmark，也不声称完整1G峰值验收。
