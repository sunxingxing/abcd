# 恢复条件审计

## 记录原则

保留共用证明、适用前提、等价变体和反例。非公开输入的复现步骤和运行记录由本地
回归套件维护。每次修复仍须按[项目规则](../../../AGENTS.md)回答四个问题。

1. **原因是否共用。** 定位第一个没有满足的语义义务，沿定义和使用追踪已有证明，
   核对所有消费者。诊断文字相同不能单独证明原因相同。
2. **还有哪些触发方式。** 改变寄存器分配、复制、控制流拆分、异常路径和求值组合，
   分别检查等价变体以及副作用、接收者或绑定身份发生变化的反例。
3. **可以复用到哪里。** 记录可复用的语义前提、独立验证范围和未覆盖的边界。
   不得把局部图形、固定偏移、样本名称或少数操作码序列当成语言规则。
4. **谁负责统一证明。** 指出分析结果的所有者、修订失效条件和交接路径，
   比较实际构图与求解次数，并用独立的可观察行为测试核对输出。

## 异常处理器读取循环中的词法绑定

绑定的身份取决于实际到达该异常边的作用域实例。使用环境重放的选中后可达性结果，
排除选中后同一分配位置再次执行的情况。源码放置验证暂存时的真实绑定、初始化、
选中前的重新分配以及源码处理器入口的对应关系。正常路径仍读取普通绑定，只有
匹配的异常边使处理器提交闭包。延后读取保留抛出之前及清理过程中对原单元的写入。
入口检查依赖原生异常处理器的语义。中转或共享入口无法建立同一对应关系时仍保留
恢复缺口。 [环境到达](../../../src/analysis/exception_environment.cc) [源码重放](../../../src/source/close_frame_selection.cc)

## 数组剩余项写入的异常交接

- 步进重放证明属性写入的原异常派发，关闭重放核对耗尽分支传播同一异常。源码控制按原始字节码位置将实际关闭和写入关联到已验证的收集区间。外层处理区可在区间之前进入，实际失败落点仍须在区间内。失去重放证据、写入位置或正常控制证明时仍保留拒绝。 [步进重放](../../../src/source/array_pattern_step.cc) [控制交接](../../../src/source/phased_method.cc)
- 自建变体覆盖有无前置元素、继承 setter、处理器没有标记耗尽的反例及宿主绑定缺失。普通发布可保留其他类成员，精确运行仍须提供已验证的宿主迭代操作。 [验证状态](status.md#数组剩余项写入的异常交接)

## 类成员中异常路径的词法绑定

- 严格模式只接收已分区的实际异常到达及其备选读取。用原有捕获和记录证明核对两侧单元，再验证最终源码流的异常边与标记生存期。成员通过准备后仍有独立的发布检查。 [方法证明](../../../src/source/phased_method.cc) [发布检查](../../../src/source/record_close_frames.cc)
- 合并读取使用已有区域的实际求值位置，初始化保护使用已验证的捕获读取。只在物理环境重放需要该位置时传递保留需求。原始块拆分仍映射到同一个求值点，切换绑定、改动原值或复用旧投影位置会撤销证明。更早的循环环境更新证明仍限制含 `finally` 的部分变体。 [源码流](../../../src/source/recovery_flow.cc) [等价变体和反例](../../../tests/unit/source/record_close_frames_test.cc) [验证状态](status.md#类成员中异常路径的词法绑定)

## 成员调用实参中的对象展开输入

- 暂存字面量的展开目标是原构造的私有写入，展开源的使用通过同一构造接到原实参。共同观察核对条件测试、合流保持边及其他观察，引用区间仍验证包括方法 getter、前置字段和相邻实参在内的完整效果顺序。独立观察、接收者及方法替换的对照均验证原行为。 [共同观察](../../../src/source/joint_selection_use.cc) [行为对照](../../../tests/integration/retained_computed_literal.mjs)
- 字段个数、寄存器和合流的编译布局不参与准入。原型设置作为实参构造一部分时仍缺少引用区间的覆盖，即使可以识别其私有目标。 [引用区间复验](../../../src/source/logical_evaluation.cc)

## 在字面量最后一次定义处保留条件输入

- 暂存规划按已有字面量存储证明延迟私有构造。最后一次定义仍可读取与自身原始操作数绑定的条件表达式，其使用位置和效果顺序沿用原证明。延迟到末尾的较早字段只能读取已独立保存的条件值。检查依赖定义可用性和原使用位置。 [暂存与复验](../../../src/source/logical_evaluation.cc)
- 自建变体覆盖从入口和调用保存的较早字段，以及具有外部效果的较早展开。宿主读取、分支副作用和异常继续在原位置执行。含同一末尾展开的成员调用还须证明原方法引用与实参间的求值顺序。 [行为对照](../../../tests/integration/retained_computed_literal.mjs) [调用复验](../../../src/source/call_plan.cc)

## `for…in` 异常边的私有枚举器

- 异常边和正常边共用已验证的 Phi 复制归属。只有确认由原生协议接管的输入免于分配异常暂存槽。槽分配、求值活跃性和发射复用这一结论。属于用户变量的同边输入仍按原抛出点保存，并在处理器入口提交。 [复制归属](../../../src/source/phi_copy_verify.cc) [异常暂存](../../../src/source/exception_copies.cc)
- 自建字节码让两个可能抛出操作携带不同的寄存器版本，并在处理器继续原循环。自复制、额外寄存器传递和较长复制链应保留同一个枚举器；伪造的暂存槽须被复验拒绝。 [归属和发射回归](../../../tests/unit/source/for_in_plan_test.cc)

## 数组解构关闭前的绑定写入

- 已验证的元素绑定可以通过正常入口上的纯寄存器复制写入最终存储。按原顺序保留这些复制及其已验证的元素传递，随后才进入关闭。复制须读取已恢复的元素值或本入口此前保存的同一值，并保持迭代器与关闭状态的身份。原入口、异常派发和作用域检查继续适用。 [元素与关闭交接](../../../src/source/array_pattern_normalize.cc)
- 外层处理器的活跃寄存器仍由原拓扑的活跃性求解确定。关闭重放分别登记正常出口与异常出口真正改变的版本。此前步骤的删除写入仍参加异常活跃性检查。自建对照分别注入步进和关闭故障，观察旧值、新值、异常身份及迭代顺序。 [关闭出口证明](../../../src/source/array_pattern_close.cc) [行为回归](../../../tests/integration/array_pattern_default.mjs)

## 展开调用中的已保存输入

- 数组构造证明拥有私有分配、元素写入、迭代和游标事件。外层调用重放判断候选生产者是否能进入该数组的求值区间。若候选和原区间之间隔着其他事件，原读取继续使用已保存的绑定。已归属的操作数仍须完整重放，数组自身的区间必须和调用的操作数顺序衔接。 [区间证明](../../../src/source/logical_evaluation.cc)
- 剩余参数和提前取得的迭代对象都能触发同一个候选判断。自建变体改变了分支形式、展开位置和计算属性调用，并验证可见的 getter、接收者、迭代和异常。普通值调用中，部分跨条件的展开实参仍缺少从已验证的数组尾部到调用输入的消费证明。 [行为回归](../../../tests/integration/call_spread.mjs)

## 嵌套条件中提前求值的保留输入

- 保留值须由当前内层选择的原始 Phi 入边读取。沿已验证的值标识确定同一存储和同一次求值，随后复用条件前缀的单入边、效果覆盖和顺序证明。外层条件失败时不执行前缀，外层条件成立时在内层测试两种结果之前都求值一次。 [前缀与入边证明](../../../src/source/logical_regions.cc)
- 下游成员调用对实参的需求可用于发现候选，不能替代前缀归属证明。跨区间或夹杂未归属效果的前缀仍由原语句控制和独立树复验处理。自建对照核对提前读取、只在备选臂读取、额外观察、异常传播和调用接收者。 [树复验](../../../src/source/tree_flow.cc) [行为对照](../../../tests/integration/nested_phi_argument_scope.mjs)

## 生成器调用时的外层默认值

- 生成器创建点界定调用前缀。参数证明只在这段前缀求正常路径的后支配关系，原始异常边与恢复后的出口继续单独检查。恢复后循环无须正常结束，字面量默认值和捕获默认值都使用同一边界。 [归一化](../../../src/source/generator_completion.cc) [参数证明](../../../src/source/phased_parameter_defaults.cc)
- 签名上的外层引用必须对应缺参分支上的同一次原读取及其可传播到调用者的 TDZ 检查。用原语义值标识核对复制和合流，检查原始操作是否还有其他消费者。残余树继续核对实际外层单元和声明，不把读取移动到首次恢复。属性访问、计算表达式和需要私有包装的捕获仍需要额外证明。 [读取保护](../../../src/analysis/guarded_reads.cc) [签名对应](../../../src/source/phased_parameter_signature.cc)
- 同步生成器的最后一个重抛处理器可以与保护区终点分开。只在逐条证明中间保留指令无法抛异常后接受该区间，仍核对处理器、内部保护区和原控制边。异步结算处理器继续要求原区间终点。 [处理器范围](../../../src/source/async_handlers.cc) [自建行为对照](../../../tests/integration/generator_default_captures.mjs)

## 嵌套迭代关闭的物理交接

- 内层关闭的成功边可以直接到达后续动作，也可以先进入已核实的外层关闭入口。关闭入口分析核对原始边、不同迭代器身份和外层归属，待处理的完成记录继续保存最终目的地。 [关闭入口](../../../src/source/close_entries.cc)
- 循环体归属使用成功边的实际落点。支配子树须由同一迭代器已验证的退出覆盖全部外部入边，且不支配该迭代器的获取或推进。状态记录、正常结果、关闭异常和替换完成继续按原证明检查。 [落点与入边](../../../src/source/close_completion.cc) [循环体归属](../../../src/source/close_loop_body.cc)
- 普通返回、并发结果通知、多个返回位置和外层捕获复用同一事实。关闭方法缺失、抛错或返回原始值继续按各自语义执行。带内部处理器或显式清理的部分组合还需要单独证明源码完成路径。 [行为对照](../../../tests/integration/loop_exit_nesting.mjs) [验证状态](status.md#嵌套迭代关闭的物理交接)

## 对象字段中的条件调用和跨区间常量

- 已核对的嵌套字面量实参可跟随原调用进入条件 Phi。选择发现从既有参数和暂存字段索引查询结果需求，之后仍须证明条件的实际入边、原属性定义、键和右值的求值顺序，以及相同异常去向。 [选择发现](../../../src/source/phased_selections.cc) [字段区间](../../../src/source/phased_object_operands.cc)
- 可重现的叶值须是经类型化证明的无副作用立即数，支持为单个跨区间使用保存和为多个使用保存两种来源。已有原子发布只在原使用点重现常量。用 getter 替换纯值的对照继续在选中的分支执行原读取。 [立即数判据](../../../src/source/evaluation_liveness.cc) [运行时对照](../../../tests/integration/retained_computed_literal.mjs)

## 迭代器控制中的延迟声明作用域

- 词法生存期检查提供原始声明写入和逃出该范围的闭包创建点。前向控制重排只使用这些位置决定可见范围，声明仍在首次提交的写入处执行。 [生存期检查](../../../src/source/cell_lifetime.cc)
- 普通异常流和迭代器控制流使用同一阶段到控制单元的查询。关闭消耗的私有阶段没有独立作用域。原生关闭、继续、提前退出和异常去向仍由同一关闭证明及独立控制验证负责。 [异常控制](../../../src/source/exception_control.cc) [循环控制](../../../src/source/loop_control.cc)
- 检查保留初始化前读写、重复调用、迭代器正常耗尽及关闭抛错。若一个布局调整使其他绑定的已初始化读取离开作用域，整棵源码树仍被拒绝。多个独立声明同时需要调整时，还缺少联合布局证明。 [行为对照](../../../tests/integration/phased_deferred_scope.mjs)

## 异常路径读取调用帧的初始局部值

- 固定运行时的 `CALL_PUSH_UNDEFINED` 和汇编解释器 `PushVregs` 初始化新调用的局部窗口。入口事实只覆盖该窗口中由 SSA 标记为 `MethodEntry` 的寄存器，ABI 参数、调用累加器、词法单元及提交的写入保留各自的证明。规范化续点沿原 SSA 关系传输，不产生第二次初始化。 [共用入口事实](../../../src/analysis/frame_entry.h)
- 普通和异常分析借用各自的 SSA 值集合，使用同一入口规则。正常存储和异常读取经原 Commit、Catch 边判断先后，拷贝或寄存器布局变化无需额外匹配。无绑定的诊断导入仍按其保守入口契约运行。 [阶段对应检查](../../../src/analysis/phased_value_check.cc)
- 自建字节码覆盖直接读取、经复制读取和异常前已写入。测试以 getter 返回或抛错、接收者为空和裸入口累加器作对照，保留原读取次数及返回值身份。 [阶段反例](../../../tests/unit/analysis/phased_value_import_test.cc) [行为对照](../../../tests/isa/native_frame_test.py)

## 词法绑定与声明时机

[初始化分析](../../../src/source/binding_initializer.cc) 提供最终写入和首次观察证据。
[名称规划](../../../src/source/class_names.cc) 沿捕获链解析声明并检查作用域。
[测试](../../../tests/integration/native_function_names.mjs) 同时验证原始和重定位的
初始化、提前读取、提前捕获、同名形参、字段冲突与闭包写入。
时序或身份无法证明时保留原始表达式。

## 保留的通用分析记录

## 可选成员调用与实参准备

当一个受保护的可选调用结果进入后续可选访问时，外层非空分支可能有已验证的实参准备。无效果限制遗漏了这种合法情况。[空值语法规划](../../../src/source/nullish_syntax.cc)对同一原始发生点和相同连接顺序复用效果标识。调用进入后续链时，只移除已由私有读写索引证明的结果传输。首个访问仍消费其原先的效果，保留短路、接收者、实参个数和异常到达。各语法点独立保留身份，相同打印文字和相同结果不足以合并两个事件。

[阶段对照](../../../tests/unit/source/optional_statement_test.cc)验证原始前缀的逐事件顺序和规模，反例覆盖无实参的调用、被改写的被调用者和外部观察。保护区内具名与计算读取、多个实参及连续调用通过[原始源码行为对照](../../../tests/integration/phased_optional_literal_projection.mjs)。仍无原生求值槽且无法证明可忽略的前置效果继续拒绝。

## 嵌套对象字面量的成员安装

父对象安装流程中的一个操作数可以携带完整的子对象安装。原始前序可能是子对象的描述符安装或最后一次字段写入。将整段归给父对象会混淆接收者，并丢失子对象的观察边界。[对象成员投影](../../../src/source/class_definition_projection.cc)按真实对象身份分别验证两段安装。子对象从自身分配开始，所有安装效果必须被其独立链覆盖，唯一外部观察必须是已记录的外层操作数。父链仍以子对象分配之前的原始事件核对前序。阶段反例保留无归属副作用、提前暴露和重复引用的拒绝，跨块变体验证纯传输不会影响结果。[阶段对照](../../../tests/unit/source/class_initializers_test.cc)

[字面量计划](../../../src/source/literal_plan.cc)与后续源码流复验继续证明子对象如何进入语法、成员键和异常边如何保留。子对象经条件选择的边只在部分路径执行时，还需要消费选择合流的逐边归属证明。现有直通证明覆盖单独、同级和多层子对象。[源码对照](../../../tests/integration/entry_object_accessors.mjs)

## 模块导出名的 SDK 兼容拼写

普通本地导出在最终打印时使用原公有名称与原局部槽。字符串形式在现代 JavaScript 中合法，但固定的动态 SDK 要求公有名称采用标识名语法。对现有[名称分类](../../../src/source/member_key.h)能够表示为 `IdentifierName` 的名称，[源码发布](../../../src/source/record_tree.cc)选择同名的标识名。语义仍由别名所指的同一活绑定和导出名决定。自建普通及默认导出验证绑定，包含空格的名称验证字符串拼写和身份。非 ASCII 的名称仍使用既有字符串路径。 [绑定与字符串名测试](../../../tests/integration/record_tree.mjs) [原样回编译](../../../tests/integration/loop_exit_nesting.mjs)

## 生成器返回时的嵌套迭代器关闭

原发射条件排除了所有有外层迭代器的关闭入口，遗漏了生成器 `return()` 依次关闭仍活跃的迭代器的行为。`yield` 原始返回边和载荷仍由[求值分析](../../../src/source/for_of_evaluation.cc)验证。发布后的[源码流复验](../../../src/source/for_of_recovery.cc)从暂停点定位同一关闭入口，跟随原合格端口核对每层协议和异常结果，复用关闭尾部检查最终抵达调用者。保留需要独立证明的 `finally`、关闭守卫及委托返回边界。异步生成器带 `await` 的嵌套暂停点仍需核对返回恢复和异常续点。

[自建行为对照](../../../tests/integration/loop_exit_nesting.mjs)在 SDK API 18 和 24、O0 和 O2 下覆盖单层及多层，比较通过 `return`、`throw` 及普通耗尽时的效果顺序、错误优先级与 `catch`。同一次复验对每个合格关闭状态处理一次。外层迭代器的数量无需额外匹配分支。

## 外部类创建帧的词法槽越界

异常路径的替代槽需求来自原帧回放。普通闭包逐层重定位这些需求时，家族根能通过
已验证的类安装继续到实际外部创建者。该安装已经由创建关系检查核对记录、类创建
操作及原始位置。每条普通闭包边还核对实际捕获的环境引用。只有环境索引查到
原分配及其明确容量时，才记录越界读取。未证明的上级、Sendable 捕获和条件帧
不提供容量证据。 [创建链检查](../../../src/source/family_file.cc)

原槽范围检查从有序需求列表消耗同一个局部前缀，再将剩余深度重定位到父创建者。
外部类安装沿用同一个查询，原帧观察、异常路径和源码捕获绑定仍分开校验。
每条创建边只查询一次链，每个需求只查询一次所属的分配。自建变体在两种闭包深度
和两种外层容量下检查越界与合法槽，并对照普通路径的结果。越界分支保留已有近似
语义，只细化无法忠实表示的读取。 [自建回归](../../../tests/integration/terminal_close_frame.mjs)

## 闭包创建链上的物理入口帧

模块环境是完整普通词法链的底部，模块读取器提供可验证的入口。普通类在已证创建点
捕获其实际帧。普通闭包的创建绑定带有原位置的环境引用。检查引用与环境分析一致后，
将当前局部帧数加到仍存活的入口前缀上。入口前缀不足以证明剩余祖先时，仅保留已证明
的局部前缀。Sendable 捕获带有独立的环境来源，不消费普通创建者的帧计数。
[创建与帧查询](../../../src/source/class_creator.cc)
[创建边归属](../../../src/source/family_file.cc)

家族按已有的父先子后次序传播一个定长的入口证明。方法环境分析消费该证明来核对实际
执行的弹帧。源码发布复用同一结果和已经检查的直接创建者，仍回放迭代器关闭的异常到达、
帧观察和源符号。普通类根和直接模块闭包原有的证明都沿该入口使用。每条创建边只查询
现有环境索引常数次，文件及图的所有者仍由原创建和环境分析检查。
[方法分析](../../../src/source/phased_method.cc)
[源码流核对](../../../src/source/close_frame_selection.cc)

自建用例使用具名与箭头闭包、类和模块创建者以及多层捕获。闭包深度变体检查正常耗尽、
关闭 getter 抛出和异常身份。处理器确实读取受影响的捕获值时继续要求物理槽及源码绑定，
定位更精确的近似输出仍保留原语义前提。超出当前闭包已绑定集合的替代槽仍须通过各层
创建者的真实捕获链取得可发布的绑定。
[自建行为回归](../../../tests/integration/terminal_close_frame.mjs)

## 条件实参前的字面量求值

字面量计划已登记调用和较早实参内部的原始使用。条件实参的前缀检查原先只认
直接用于调用的字面量操作数，因而在实参内部的读取止步。普通调用、成员调用、
计算属性和多个较早实参的自建对照均复现该拒绝。条件之后的访问和调用前已经保存
的值仍通过各自已有的证明。 [行为对照](../../../tests/integration/phased_array_spread_selections.mjs)

将现有原始使用链查询用于前缀和后缀。前缀只借用到达同一调用的精确实参位置，
复用字面量的操作数归属。相邻读取和守卫仍经过原位置的异常派发与保存检查。
前缀在最终求值事件关闭这段归属，并核对与前一个实参的顺序。其他有序效果、
归属未闭合的实参以及位置不同的使用仍会被拒绝。数组的原始事件和控制边继续独立回放。
[前缀与后缀校验](../../../src/source/phase_selection_operands.cc)
[数组区间复验](../../../src/source/phase_composition.cc)

自建对照通过记录 getter、键转换、调用接收者、方法替换、条件两臂、数组展开和
抛出事件验证结果及异常身份。相同语义适用于不同调用宽度。接收者自身经另一个
选择计算的部分优化产物，以及数组内部无法归属的短路合流，仍需要各自的控制
归属证明。当前查询以原始使用作为依据，未增加操作码或控制流形状分支。

## 赋值结果的异常区间归属

表达式归属使词法写入随使用点执行。即使写入无异常边，跨区间放置也会改变
源码树中的词法归属。原计划只验证已捕获绑定的可用性、效果和执行路径。自建
阶段对照使用同一个写入和属性读取，仅改变保护区起点。旧规划在两种区间下都
内联，当前规划在跨区间时保留独立写入，在相同区间时保留内联。复验拒绝把
跨区间的旧归属重新提交。 [阶段对照](../../../tests/unit/source/assignment_values_test.cc)

赋值结果规划及复验借用原始异常分析的区间索引。常规使用按所属操作定位，
合流操作数按原入边的源定位，然后比较最内层区间及其正文或处理器归属。
同一图及其修订内复用索引。一次候选查询和一次计划复验各用常数次索引访问，
无新增图、持久索引或控制流遍历。跨区间时使用现有独立写入与原右值路径。
同一区间仍须证明接收者、写入可观察性、执行次数和效果顺序。
[赋值规划与复验](../../../src/source/assignment_values.cc)

具名与计算属性、两个条件分支、捕获和抛错均有源码行为对照，比较词法值的
身份、getter 与键转换的顺序及捕获异常。比较隔开的指令位置和 200/201/400
条空操作。体现在不同原区间的语义等价移动仍需要单独的源码位置证明，例如
两侧位于已证明会被消除的转发处理器中。现有复验继续负责检查最终表达式位置。
[源码对照](../../../tests/integration/assignment_snapshot.mjs)

## 关闭异常后的不可观察入口帧

关闭失败引起的帧差异由原始异常边和共享捕获链回放检查。入边须证明
到达同一个调用入口帧。异常路径可以有已经通过源码流校验的属性读取、
调用或新的异常，但至多弹出一次已证明可读取的入口帧。词法访问、捕获、
调试、挂起和后续弹帧仍需要独立证明。此前用于读取特定槽的推断若屏蔽了
未独立证明的提交边，也不能用于此校验。

锁定的发布版运行时通过 TaggedArray 读取 `POPLEXENV` 槽。普通模块链
已证明入口和 GlobalEnv 边界，Sendable 类构造器和成员由原类安装提供
`SFunctionEnv`，对应槽位保存构造器。该值无需是可继续操作的词法帧，
因此仍须检查后续无观察。其他运行时或未知入口沿原物理帧选择路径。
[捕获链回放](../../../src/analysis/exception_environment.cc) [入口证明及源码交接](../../../src/source/close_frame_selection.cc)
[运行时布局](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/lexical_env.h)
[行为对照](../../../tests/integration/terminal_close_frame.mjs)

## 异常帧合流中的 Sendable 类身份

代表性声明环境只提出调用入口的祖先地址。原帧 SSA 沿每个可达 Phi 输入
归一化选择，普通局部前缀按既有祖先索引跳过。不同地址输入和改变同一
Phi 祖先位置的循环依赖不能证明固定身份。每个已发现的 Phi 只检查一次，
保留的是已校验的入口深度。类树还核对原指令、工作阶段、实际创建点和
构造器或成员对应的 `SFunctionEnv`。闭包创建处的父链识别、动态词法槽
读取和关闭失败后的终止证明仍各有边界。 [祖先校验](../../../src/analysis/environment_frame_projection.cc)
 [类作用域](../../../src/source/class_inner_scope.cc) [阶段反例](../../../tests/unit/analysis/phased_environment_test.cc)

## 字面量中的 Sendable 类名读取

数组、对象和调用的求值规划按已有的 `EvaluationShape` 合成有序读取。
`SendableClassLoad` 与槽读取使用同一求值能力，`PushSendableEnvironment` 仍由
其环境归属路径处理。类名可否输出独立取决于原始读取的环境祖先、类创建点及
作用域凭据。树复验核对修订和每处读取来源，拒绝缺少凭据或错误的绑定。
数组游标、提交、逃逸、接收者、异常顺序和一次性求值继续沿用各自检查。
无需添加寄存器、基本块或固定字段布局条件。 [求值能力](../../../src/source/evaluation_shape.cc)
 [发射和校验](../../../src/source/tree_operands.cc) [作用域证明](../../../src/source/class_inner_scope.cc)
 [行为对照](../../../tests/integration/sendable_class_operands.mjs)

## 静态成员作为实例初始化器的 home 来源

同一个初始化器的实际 home 可以是类原型、类构造器，或以其中之一为根的成员
对象。保留身份索引和词法槽求解继续核对同一次帧分配、唯一到达的写入和实际发布
位置。普通值图为共享的 home 链记忆来源，构造器来源不会产生对原型的消费。
字段语法只能使用经验证的接收者。实际 home 不是原型时，如果初始化器或继承
其 home 的箭头使用 `super`，不能移入字段语法。槽覆盖、普通读取及跨作用域观察
继续由既有证明拒绝。 [私有名证明](private-names.md#绑定与发布边界)

## 对象剩余属性的读取键与排除键

Ark 前端对同一个计算属性名分别产生 Get 输入和原始排除值。两个值可以不同，
也可能来自会抛错的独立求值。现有对象剩余属性分析保留两份快照，复用源值身份、
非空证明、效果顺序、异常处理器和作用域校验。打印用临时的私有布尔绑定在 Ark
前端的两次读取中选取两个原值。表达式排序使用同一保留表，避免内联任一快照。

当前表示仍要求 Get 到复制之间的可观察效果可由同一个模式接管。若下一字段的
键生产者插在两个 Get 之间，或者分离的键与字段默认值合流，仍需要每个字段自己的
前缀和异常端口。这个边界来自当前表示。阶段测试验证不同接收者的反例和等价的
控制流拆分，端到端测试覆盖调用、异常和计算键的运行结果。
[证明和边界](isa-object-rest.md)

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

## 2026-12-01 私有字段定义和赋值的边界

私有字段定义与公开字段定义使用同一接收者身份和源码操作数对应校验。原作用域的
字段编号来自私有名窗口和 Before 地址证明。定义在成功提交时生效，原异常路径保留，
跨块搬运沿用现有值别名。普通私有赋值、错误接收者和其他类的编号都不能充当定义。
后续发布由包含字段和成员的类持有，还需校验字段顺序及原安装事件。
[证明与适用边界](private-names.md#方案扩展现有-owner)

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

## 2026-11-30 字段谓词与较早调用的实参归属

已核对归属的属性和实参可由同一个较早表达式执行。后续条件只需在已有支配
关系上确认原效果和该表达式均完成，不再要求每个内联操作另有临时变量。
候选用已回放的 UseId 找到内联根，仍校验原 Commit、源值存在性、异常安全
和可达性。在不同编译版本、优化级别和带 getter/异常的样例中采用同一证明。
已有物化结果缺失或可绕过原操作时仍不能利用该事实。
[复现、行为和阶段计数](status.md)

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

## 2026-11-30 分相字段中的已证明数组区间

含条件值的对象参数仍须在原成员查询之后完整求值。字段的唯一存储用点可
消费同一份私有数组证明，包含原始迭代展开和长度游标。根覆盖沿已封口的
字段链访问其 RHS，发布和重验复用同一数组的原始步进归属。游标经过独立
的方程、逃逸和异常检查，父字段只将真正的展开及元素操作数当作源码叶子。
外部观察者仍阻止合并，重复成员读取与不同异常状态仍需原有证明。API 17/24
O0/O2 的异常、循环、多字段和成员替换等价变体与独立观察反例均已核对。
其他尚未纳入 `ArrayInitializationPlan` 的构造继续由其各自的证明约束。
[失败点、行为对照与阶段计数](status.md)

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

## 2026-11-30 迭代取得与已保存的操作数

树结构遍历可能先访问续接，再访问写入可迭代值的分支或受保护体。
这只影响校验见证的登记次序。取得原始迭代器时仍核对语句位置和异常
派发；所有赋值证据及原始边复制收齐后，使用已有循环索引把原始
可迭代值与实际源码叶绑定对照一次。伪造绑定、跨域读取和完成协议
继续受独立核对。该变更不放宽编译器布局以外的其他限制，例如尚拒绝
的带标签关闭续接。
[成对验证与开销](status.md)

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

## 2026-11-25 多个迭代器协议共享外层处理器

外层处理器范围的存在性用于完成路径的边界分类。同一个 catch 可执行多个
先后或嵌套的迭代器，各次关闭仍保存实际协议、原始进入边、待完成值、关闭
状态及续接边。完成端口的校验重新推导处理器存在性索引，错误标记继续拒绝。
实编译用例覆盖进入共享 catch 后正常耗尽、首轮或后续轮次提前结束、关闭
抛错和接收者身份。

## 2026-11-25 处理器范围与分散的续接传送块

推断 catch 连续范围时，所有从该处理器可达的实际操作仍参与范围计算。
连续末尾的复制和跳转也留在范围内。物理间隙之后只有无异常、无语言效果
的寄存器及累加器复制、无条件跳转或空操作时，保留原 CFG 传送边，由控制
投影核对 SSA 输入、续接点与所有权。这样可避免把间隙中的其他分支包含在
catch 内，也不会移动属性读取或调用。异常派发和普通入口继续独立验证。

覆盖两个 catch 的四条交错复制路径、额外拆分的控制块、三种动态版本和显式
范围对照。将分散块的复制换为可抛错全局读取后仍拒绝跨范围输入。只有连续
范围能够容纳实际操作时，现有树表示才可承接边上的传送。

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

## 投影循环的耗尽和其他退出

已验证的原生耗尽边保留为循环的普通续接。同一投影循环还有可达出口时，
沿用共有的前向标签放置和独立复验。原始分支仍带原边，内层循环耗尽后
离开外层循环则以该内层循环的完成为来源。循环头、分支和落点均从已有
拓扑与各自的耗尽凭据核对，不依赖具体寄存器或基本块布局。

另一循环的耗尽证明不足以允许当前投影循环使用标签放置。改写来源或
缺少耗尽边的阶段负例继续拒绝。关闭后保留返回仍需由源码流验证完成
目标。参考 [循环控制](../../../src/source/loop_control.cc) 和
[阶段回归](../../../tests/unit/source/loop_exit_test.cc)。

## 内层耗尽后关闭外层迭代器

原始保护范围证明了仍处于某次迭代的普通节点。执行中的原生关闭端口
为相应返回提供同一个作用域约束。出口归属把这些已验证的节点映射到
当前循环父链。尾部没有回边时，其外层作用域仍可由这份凭据和完整前驱
计数共同确定，源码继续在原位置执行计算、关闭和返回。

独立入口、外部前驱和不兼容的循环归属均阻止重新归属。关闭已被原始
守卫绕过的返回不提供活动迭代作用域。原生耗尽边及异常完成继续由各自
的检查核对。参考 [阶段回归](../../../tests/unit/source/loop_exit_test.cc)、
[源码行为对照](../../../tests/integration/iterator_exhaustion_sequence.mjs)
和 [验证记录](status.md#内层耗尽后关闭仍活动的外层迭代器)。

## 2026-12-03 枚举异常进入外层迭代器关闭

`for…in` 的获取和推进保留各自的原始异常边。若原目标是外层
`for…of` 的原生关闭，枚举复验读取已核对的关闭入口。透明重抛由
协议转发复验解析并记录，枚举按同一原退出、物理 handler、源事件
和终点核对已有记录。物理 catch、原生关闭、透明重抛的原始效果、
完成值、异常顺序和接收者各用自己的证明。编译器分配不同寄存器、
增加第二个枚举或在同载荷路径增加重抛层时，仍查询同一结果。
有可观察效果的用户 catch 需要独立处理。将错误替换后继续抛出的
catch 保留其作用，吞下错误并继续执行的嵌套 catch 仍有输入证明缺口。

## 枚举推进前的迭代器搬运

枚举推进前缀表示可能在推进前执行的操作。外层原生迭代器已验证的
无效果搬运可以进入该前缀，由原有迭代器归属消耗。枚举前缀校验借用
同一求值计划的 `IsForOfTransport` 证明。任意迭代器事件、带效果操作
以及归属不明的写入继续按原义务检查。异常快照、关闭和源树流仍分别核对。

此检查与寄存器、布局及同步或异步标记无关。自建对照复现两种 SDK API
下的优化拒绝，并覆盖空枚举、内层提前退出、迭代器和代理的可观察事件，
以及异常关闭。内层直接返回的优化变体还需要树流完成证明。
参考 [校验](../../../src/source/for_in_emission.cc) 和
[自建行为对照](../../../tests/integration/for_in_protected.mjs)。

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

## Trailing array elisions and spread cursor gaps (2026-12-13)

The pinned Ark interpreter's `STOWNBYNAME` fast path invokes the internal
array length accessor. `JSArray::LengthSetter` extends vacant indices without
writing elements. `RuntimeStArraySpread` also retains its starting length
when it consumes no values. The array planner resolves `length` from the
original pool and handles both operations in the private array cursor proof.
Every indexed commit and length extension still has its original ordered
event. The proof checks identity, the first external observation and catch
state before withdrawing private cursor operands.

Gaps use numeric counts in the plan and tree. Their storage is proportional
to the operations, with output charged at each emitted group of commas.
Verification independently compares the original cursor equations with the
number of holes before and after present elements. The same proof handles
register copies, split blocks and independently compiled sparse literals.
Truncation is outside this source representation, and an intermediate
extension relative to an unbounded spread still needs an overflow proof.
Sparse arrays cannot be flattened into argument carriers because those
reads can observe holes through the prototype. Tests check sparse property
descriptors, present `undefined` values and iterator or operand exceptions.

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

## Completed staged literals on exceptional inputs (2026-11-24)

Phi operands read the value on their original incoming edge. The source of an
exception edge is the throwing operation's Before phase. Staged literal
verification therefore asks whether the final write's successful Commit
dominates that read, using the same full CFG as for normal consumers. The
allocation's activation constraints still exclude re-entry before completion.
A throwing initializer can abandon the new object, and its Before phase
cannot use the successful result of the same write.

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

## 实参求值树与原生成员引用的边界（2026-11-24）

选择发现与操作数计划复用同一次实参归属求解。操作数可经多个急切求值节点
抵达成员调用；已证明在属性读取前可用的合流值继续由原始控制边持有，引用
区间内的选择只迁移自身的求值。该边界由原始值的支配关系定义，独立于消费
操作的种类、实参数量和来边条数。仍需检查区间内的作用域、异常分派和求值顺序。

## 对象字段的选择归属重放（2026-11-24）

完成独立选择后，同一值的可用语法可能暴露更多字段候选。构建可发现候选，
重放只用已发布的选择建立字段及继续边归属，然后按原始作用域、效果和操作数
校验整体区间。候选数量和字段布局不决定已发布区间的入口，分支与操作数索引
沿用线性遍历。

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

## 后续实参内的已证明成员调用（2026-11-25）

分相成员引用的后续实参可以包含另一个成员调用及其选择实参。内层成功检查
后携带原成员读取、引用、调用正常完成点和唯一实际实参的对应关系。外层
按原先的位置检查内层接收者的求值和异常派发，再从正常完成点证明后续实参
顺序。已有暂存值只在同一唯一实参处重新归属。作用域检查失败沿证明依赖
传播。保存的值在外层使用点必须可用，原事件仍由内层区间证明负责。

验证直接调用、同级调用、多层嵌套、相同 catch、属主替换、访问和调用异常，
以及 200/201 个实参的 SDK 字节码。证明依赖来自实际值使用与完成事件，
不需要固定实参个数、寄存器布局或特定成员名。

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

## 对象解构中未被后续使用的值（2026-11-25）

对象模式会按原顺序读取被排除属性，再计算剩余对象。读取结果未被使用时
仍可有 getter、副作用与异常。求值计划持有经核对的模式成员和复制操作，
仅为这些操作补上源语法所需的赋值目标。语法验证复用这份计划，继续核对
实际写入、作用域、原始输入和 getter 到复制的效果顺序。不额外保存同一
对象上跟该模式无关的读取。覆盖所有字段都丢弃、部分字段使用、剩余对象
也丢弃、空值入口和 200/201/400/800 个字段。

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

## 完整模块中的私有字段和原型成员（2026-12-01）

模块入口采用清理和捕获分析已核对的原始类和原型安装身份。普通成员和 getter、
setter 共用创建点、实际安装点和捕获深度对应。最终类树核对实例初始化器、
原始模块写入及全部字段安装。条件和计算键可通过原有 SSA 与效果顺序证明。
完整入口和部分前缀各自验证自身覆盖边界，不能从另一方推导原始事件对应。
原始普通方法启动的生成器在已核对的私有类作用域内沿用已有打印封装，
并在 Ark 上核对方法 ABI。SDK O0/O2 夹具相同检查覆盖局部与外层捕获、
计算键合流和不同接收者。捕获导致私有名可观察或子初始化器未完成时，仍保留
部分输出。静态字段、私有方法与独立品牌的完整入口证明仍有缺口。

## 并发指令证据的树所有权（2026-12-01）

并发指令的请求与原始异步证据使用原有的容量所有者。准备、普通输入、分相输入
及源码树测量都使用同一费用口径。单函数和家族仅在树接管时转交已有费用，继续
保留各自在用的解析结果。是否存在异步挂起、捕获、异常及局部值拷贝由已有验证
判定。证据比源码语法大时也必须完成全部通知、范围和请求验证。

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

## 嵌套调用共享前后异常快照（2026-12-01）

已验证的分相调用提供读取和调用两个阶段。实参祖先沿原内联求值路径扩展该
证明。每个外层读取须共用前一个阶段，每个外层调用及中间可抛求值须共用后一
阶段。两个阶段之间继续使用原选择和并行复制排程。区间内的较早实参沿已有
有序前缀证明保留其确切使用位置。异常排程消费同一祖先链，独立核对原边、
快照内容和保存位置。读取或调用端存在额外状态变化时仍须保留各自的异常归属。
等价变体、反例和已发表源码对照见[状态及证据](status.md)。

## 复用内联调用的前缀区间（2026-12-01）

完成的调用区间由原 callee 与 Commit 标识。外层实参前缀可以接续内联调用，
实际调用仍归原求值根。越过内层选择前须有完整的本地引用证明，到达求值根前
的效果必须持续归属于该根，并保持处理器与异常快照。内层组失败沿现有组依赖
传播到外层。独立验证从同一图和原用途重查，不使用调试诊断或布局特例。
[等价形态和对照](status.md)。

## 条件对象臂内的成员调用（2026-12-01）

已归属某字段的内联子表达式，通过现有字段和分配身份参与同一个求值
区间。构建和校验都要求当前区间拥有该构造，并核对精确操作数、消费
次数和副作用顺序。接收者身份继续由原调用证明验证。相同模型覆盖
可选链、强制转换、不同字段顺序及构造参数。局部 catch 仍要分相
证明。两条新增记录和一份旧源码字节差异均有独立验证。
[失败位置、等价变体和对照证据](status.md)。

## 数组解构关闭后的共享续接（2026-12-01）

数组关闭回放用实际执行的最后一条指令界定物理折叠范围。所有正常结果必须
到达同一续接，并保留一条原始跳转。原异常派发、续接入口的活跃值、保护区和
外部入边分别核对。规则适用于任意被跳过的分支布局。含独立尾部复制或续接不
同的路径仍需原续接及活跃性证明。[编译变体和语义反例](status.md)。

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

## 保留条件值的对象字面量

原有字面量计划证明对象在最后一次定义成功前不可观察，并检查每次循环
重新创建对象的生命周期。普通求值计划先尝试将完整构造归属到已有选择
或引用区间。独立选择只供应某个早于提交的字段、且没有单独保存值时，
保留原始边复制。最终提交读取同一个已支配该位置的值，保留条件分支及
其副作用原先的执行位置。分支和字段的关系来自已有操作数及定义索引。

延迟构造只移动私有存储和已经取得操作数的无用户效果定义。在最后一次
定义处执行的对象展开保留原始 Proxy 陷阱、getter、异常和字段顺序。
带缓冲区的对象还要用文件解析结果确认只有数据常量，缓冲区中的方法或
访问器需要独立的创建环境证明。提前执行的对象展开可能有用户效果，逐
字段暂存目前缺少在原位置执行该效果并在稍后提交中重用结果的表达形式。
分相异常和直接向末尾展开提供独立选择的输入仍需相应的归属证明。
参考 [求值与回放](../../../src/source/logical_evaluation.cc)、
[树语义校验](../../../src/source/tree_operands.cc) 和
[自建回归](../../../tests/integration/retained_computed_literal.mjs)。

## 数组展开的后续实参

条件实参的后缀检查沿字面量已有的嵌套使用关系找到后续实参。每一步
都保留原操作数和它的实际拥有者。这样可以处理数组操作数中有多个
调用或读取的实参。后缀仍在原控制流逐事件检查源顺序、异常派发和需要
独立保留的阶段。重新验证时还核对条件合流、数组私有身份和每个事件的
归属。实参的嵌套层数、位置和调用宽度不决定能否恢复。

同一后缀遍历记忆原使用链解析到的实参，因而共享祖先无需反复遍历。
保留该缓存中的失败和成功结果。自建用例检查条件两侧、getter 替换
外层方法、嵌套接收者、计算成员、迭代和调用失败。入口绑定作为被调用者
和部分需要独立异常保存的选择仍有未完成的证明。
参考 [后续实参校验](../../../src/source/phase_selection_operands.cc) 和
[行为对照](../../../tests/integration/phased_array_spread_selections.mjs)。

## 内层暂存字段的条件归属

候选发现按唯一的原始操作数、字面量计划中已证明的分配和该分配的可用性，
确定无独立语句位置的分支可以作为字段值。是否必须使用原生字面量由完整
构造的归属决定。外层对象的展开可以使内层具名字段一起进入原生构造，
而字段的值选择已经在该构造形成之前被发现。

既有区间检查仍核对分支和效果的执行次数、原有展开的执行位置及属性定义
顺序。语义复验另外核对对象身份、各字段的原始使用以及异常。自建对照
保留对内层对象的独立观察、条件两臂、展开 getter 和 200、201 字段变体。
展开和剩余字段之间存在未归属的效果时，当前证明仍可能拒绝。
参考 [发现规则](../../../src/source/logical_regions.cc)、
[构造区间](../../../src/source/logical_evaluation.cc) 和
[行为对照](../../../tests/integration/retained_computed_literal.mjs)。

## 数组解构的循环捕获写入

元素操作数来自绑定计划确认的原取值，写入目标和封装来自原始捕获证明。
数组解构仍检查现有的操作归属、异常和顺序。源码通过私有 setter 在原
绑定时点封装并写回，避免下一次推进和关闭观察到过期状态。准备该引用
只有源码契约排除的分配失败。它不执行用户代码或读取被捕获的值。

单个和多个捕获写入、默认值和不同更新表达式按同一机制处理，不依赖
寄存器、绑定数量或更新语法。原取值与封装之间仍需有可验证的操作数
移交。独立保留的词法初始化、跨步骤可观察的其他写入以及带 rest
的组合均需额外证明。参考 [行为与边界](array-patterns.md#carried-lexical-bindings)
和 [自建回归](../../../tests/integration/array_pattern_loop.mjs)。
