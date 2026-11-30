# 私有名（`#x`）恢复

## 目标

覆盖 ISA 台账中仍为 Unmeasured 的五个私有名 opcode：`LDPRIVATEPROPERTY`、
`STPRIVATEPROPERTY`、`TESTIN`、`CALLRUNTIME_CREATEPRIVATEPROPERTY`、
`CALLRUNTIME_DEFINEPRIVATEPROPERTY`。输入解码及槽区间验证已接入，源码发布仍需
证明每个私有名的动态类归属、初始化和访问语义。

## es2abc 的编译协议（pinned es2abc 构建，`P { #x = 1; static #s = 2; … }`）

- `callruntime.createprivateproperty count, literal` 从当前环境的第一个 Hole 开始
  写入 `count` 个字段符号。随后的私有方法缓冲按方法标签及 affiliate 成对编码，
  每对产生一个方法槽。尾项记录实例方法模板数，包括 getter/setter 模板。实例
  模板数大于零时，运行时在所有方法槽之后写实例品牌符号。只有字段时，前端
  写入尾项 `0`，运行时视为没有方法的缓冲。定位写入范围与证明既有槽值可被
  覆盖是两项独立义务。
- 访问指令以 `(层级, 槽)` 指定私有名：
  - `ldprivateproperty _, depth, slot` 读 acc 中对象的私有成员；
  - `stprivateproperty _, depth, slot, vObj` 写；
  - `testin _, depth, slot` 对应 `#x in o`。
- 字段由 `#~P>#instance_initializer` / `#static_initializer` 中的
  `callruntime.defineprivateproperty _, depth, slot, vObj` 定义（值在 acc 中）。
- 字段符号没有源码拼写，经证明可重命名的字段需要合成稳定私有名。私有方法的
  函数名及可能观察的名称仍需单独验证。

## 方案（扩展现有 owner）

1. **输入解码**：`LiftPrivateProperty` 和 `LiftDefineInstruction` 检查五种指令的
   编码与寄存器。`DecodePrivateClassBuffer` 沿用公开类缓冲的方法模板校验。
   `ProvePrivateNameWindow` 对已验证的当前帧和 Before 槽值域定位写入目标，
   源码输入以 `kUnprovedPrivateName` 保留缺口。显式观察模式可用同一语义
   提升器和相位构图器保留 `PrivateNameOperation`，供布局与绑定证明区分 Before、
   Commit 和 Catch。创建保留累加器，可能在异常前部分写入查询环境。普通模式仍
   拒绝未绑定事件，观察模式的图不能作为源码准入证明。
2. **私有名绑定**：接到现有环境及捕获单元证明，在 Before 或 Commit 区分
   读取、正常安装、抛错和调用。验证具体环境实例及所属类，检查普通读写、
   覆盖、类创建重入和逃逸。槽号相同无法推出类身份。
3. **类语法**：在现有的类投影里，把 `defineprivateproperty` 识别为字段定义，
   实例字段走现有的 `ClassInstanceFields` 路径，静态字段走
   `ClassStaticFields`。成员体中的访问打印为 `o.#pN` / `#pN in o`。
4. **验收**：比较读、写、`in`、缺失时抛 TypeError、静态字段、子类实例与代理
   接收者的可观察行为。检查固定同类记录的源码和阶段计数。运行时对私有 accessor
   槽可以直接调用函数，`TESTIN` 使用运行时属性查询，原生 JS 品牌语法需要核对
   这些义务。

## 绑定与发布边界

私有名创建通常晚于方法创建。`yocto-queue` 先安装类成员与实例初始化器，
最后一次性填充当前类环境的三个字段槽。绑定应对照闭包捕获的动态环境实例，
证明分配在类或成员首次可观察执行前完成。这里可复用类投影的逃逸和完成顺序，
成员可以先捕获环境，在稍后才读取已写入的槽。嵌套回调通过既有捕获链引用所属类。
相同的词法深度、槽号或字面量实体不足以证明同一动态环境。

字段定义继承实例初始化器或静态初始化器的已证接收者和执行顺序。向原生私有字段
迁移前，应分别核对定义次数、原始异常路径以及私有槽未被普通词法读写观察的条件。
访问器和方法模板保留其自身参数、调用行为及品牌验证。品牌事实由对应的实例方法
模板产生。该证明使用已构建的工作图和输入对应，并作为类家族动态归属的事实
传递给源码校验。

## 私有名归属与接收者验证

已有的 `EnvironmentFrames` 负责 Before 的当前帧和祖先选择，槽写入分析
负责对应实例上可到达的词法写入。私有名绑定应复用这两个事实。现有写入结果中
`overwritten == false` 同时涵盖从未写入和只在部分路径写入，不能直接作为
`ProvePrivateNameWindow` 的 Hole 前提。`AnalyzeEnvironmentSlotWrites` 可在
已有槽 SSA 中一并查询任意 Before 的已解析局部槽。`kAllocation` 表示所有已建模的
到达定义都来自该环境的分配，普通 store 只在 Commit 成立。入口未知来源与
分配分开，条件路径上的写入也会保留。由 VM 的 `NewLexicalEnv` 使用 Hole
初始化各槽的语义，只有在调用方另外排除未建模或间接写入后才能推导 Hole。
已有槽 SSA 对请求的帧保留一个共同的可能写入定义。私有创建 Before 的查询
读取指令执行前的值，可能写入定义随后流向成功和异常边。新分配会重置该定义，
互不相关的帧不会相互污染。有无法选择物理帧的私有创建时，当前实现保守地
不返回明确的写入来源。确定写入区间、类首次可观察执行和已捕获环境实例的
归属仍需单独验证。

对 `yocto-queue` 和 O0/O2 编译的等价类，探针直接用原始方法构建观察图，
将创建 Before、正常后继及异常处理器的槽查询提交给同一个 SSA 求解。
`yocto-queue` 的 PC 135 前三槽只有分配定义，槽 3 已写入。PC 61 的类创建
选中同一局部帧，类成员捕获与首次执行仍需单独核对。槽 0 的明确分配来源
在成功和异常边之后都撤销。两份编译夹具保留各自处理器，字段都从槽 0 开始。

同一个槽 SSA 还保留局部帧上最近一次成功的类创建。它在类 Commit 定义，
在新环境分配时重置。合流输入必须都指向同一个 Commit，异常绕过 Commit、
来自入口或不同类的输入均不能产生候选。私有安装只接受当前帧的候选，
不会借用祖先环境中最近的类。动态选择尚无法排除别名时保守拒绝。
候选只说明输入事件的对应关系。类首次发布、成员何时执行以及私有槽的
全生命周期仍需证明。

成员的私有操作通过已有环境帧索引解析 `(depth, slot)`。私有名读与普通词法值
读在索引里有不同类型，旧词法布局投影会拒绝未经验证的私有观察。用已知的
class-buffer 成员创建设置回接入口相对槽，`yocto-queue` 的四个公开成员共有
19 个访问选中 PC 61 的类创建对应的帧，并在 PC 135 的字段区间内。独立 O0/O2
编译夹具各有三个公开成员和四个相同条件下的访问。动态安装的成员和初始化器
还需要各自的创建和首次执行证据。

对照锁定版本解释器和运行时，普通私有字段的读写使用 `GetOwnProperty`。
`TESTIN` 则经 `RuntimeTestIn` 进入 `JSTaggedValue::HasProperty`，普通对象路径
使用允许沿原型链查找的 `ObjectOperator`。原生 JS 的 `#x in o` 在 Node 中对
原实例、`Object.create(instance)` 和无陷阱代理依次返回 `true, false, false`。
因此，槽和类归属证明只能确定所查询的键。能够继承带该符号的对象、特殊对象及
代理仍需验证对应搜索语义。这里的 Ark 行为结论来自运行时源码，尚未进行 Ark VM
差分。`yocto-queue` 当前只涉及定义、读取和写入，可单独验证这些义务。

## 依赖

静态私有字段与类的静态初始化器共用同一条路径。模块入口的
`EnvironmentCleanup` 现在保留私有操作和原异常边，以现有规则核对清理和重抛。
收集清理证据后，正常输入沿用解码指令缓冲，保留一份带异常表的原始快照供验证。
类自绑定复用该快照的清理证明和异常查找表，核对原始位置、profile 和帧布局。

`yocto-queue` 的两个处理器通过清理验证，去除异常表后的正常输入仍在 PC 135
等待私有名归属证明。模块根尚无经验证的 ClassTree，已有的成员缺口输出只能在
根和类声明成立后使用。真正把异常区域保留到源码时，类成员路径的其它要求见
[phased-class-members.md](phased-class-members.md)。
