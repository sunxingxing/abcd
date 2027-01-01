# ABC Decompiler

`abcd` 是用于反编译鸿蒙动态 ABC 字节码的命令行工具。它按 record 导出 UTF-8 源码，保留可恢复的部分，并标记不完整或近似恢复的结果。暂不支持静态 ABC。

## 下载与使用

在 [GitHub Actions](https://github.com/sunxingxing/abcd/actions/workflows/build-abcd.yml?query=branch%3Afeat%2Fabc-foundation) 打开最近一次成功的构建，从 **Artifacts** 下载对应平台的压缩包并解压。

| 平台 | 制品 | 可执行文件 |
| --- | --- | --- |
| Windows x64 | `abcd-windows-x64` | `abcd.exe` |
| Linux x64（x86_64） | `abcd-linux-x64` | `abcd` |
| Linux ARM64 | `abcd-linux-arm64` | `abcd` |

在解压目录执行以下命令。Linux 使用 `./abcd`，Windows PowerShell 使用 `.\abcd.exe`。

```sh
./abcd --version
./abcd i app.abc
./abcd d app.abc -o output -j 8
./abcd --help
```

- `--version` 或 `-V` 显示版本号和构建提交，例如 `abcd 1.0.4 (0123456789ab)`。
- `i`（`inspect`）查看 ABC 类型、字节码版本和文件大小，不生成源码或输出目录。
- `d`（`decompile`）将源码导出到指定目录。支持中文路径，路径含空格时请加引号。

```powershell
.\abcd.exe i ".\输入 目录\应用.abc"
.\abcd.exe d ".\输入 目录\应用.abc" -o ".\输出 目录" -j 8
```

不指定 `-o` 时，输出目录位于输入文件旁，名称由完整文件名和时间戳组成。目标已存在时会另建目录，避免覆盖。以程序报告的实际路径为准，中断后已写出的文件仍会保留。

## ELF64/arm64（`feat/elf`）

此分支也能检查 arm64 ELF 的函数范围，并按函数导出 `.pseudo.c`。按内容选择格式，不依赖扩展名。`inspect` 和 `decompile` 接受同一个目标配置：

```sh
./abcd i app.elf --target-profile arm64+cssc --json
./abcd d app.elf --target-profile arm64+cssc -o elf-output --json
./abcd d /lib64/libz.so.1 -o libz-output --json
```

可用 `--elf-provider` 显式指定一个或多个候选共享库。工具静态读取这些文件，不加载库或执行其中的代码。

```sh
./abcd i client.so --elf-provider libexample.so --json
./abcd d client.so --elf-provider libexample.so --elf-provider libother.so -o client-output --json
```

在检查结果或 `manifest.json` 中查看 `provider_references`。按参数顺序从零编号，每份文件记录 SHA-256 摘要。在调用的 `link_symbol.index` 与候选记录的 `import_index` 相同时，可到对应库的 `provider_va` 查看相应函数。带版本需求的导入在 `matches` 中按依赖名、函数名和版本匹配。候选保留 `binding_verified: false`，不影响严格恢复结果。

反编译时可直接在 `manifest.json` 的 `provider_links` 查找有候选的转移位置。每组按消费方的 `import_index` 关联两份列表。`sites` 给出消费方函数编号、函数内字节偏移、转移种类和槽地址。`references` 的每一项可按 `provider_references[provider_index][group][index]` 定位候选记录。`jump` 仅标记入口片段停止前遇到的间接跳转。指针加载保留装载偏移的对齐条件，不能据此断定运行时槽值。

GNU 间接函数（IFUNC）的版本声明单列在每个候选库的 `resolver_declarations`。其中 `resolver_va` 指向运行时选择实现的解析器，能确认独立函数入口时还会给出 `resolver_function`。最终被调用的实现仍然未知。

无版本要求的函数导入单列在 `unversioned_matches` 和 `unversioned_resolver_declarations` 中。这两组只包含显式提供的直接依赖中同名的可见无版本定义和默认版本。不同库可能同时匹配，参数顺序不决定运行时选择。

对显式提供且不在直接依赖列表中的共享库，`other_named_functions` 和 `other_named_resolvers` 分别列出与无版本导入同名的可见函数和解析器。它们仅供对照，无法据此确定该库是否在运行时查找范围内。

未声明类型的导入符号（`STT_NOTYPE`）只有在加载器为它声明了可核验的跳转槽时才参与函数匹配。此类候选标有 `via_procedure_slot: true`，导入声明仍显示为 `unknown`。普通数据引用无法单独提供该证据。若间接调用或入口跳转使用的指针来自这类导入的已验证写入，查看 `target_load.untyped_import` 可找到符号名、弱绑定属性、槽地址和装载偏移对齐条件。运行时值仍未知。

反编译命令还会为候选库导出严格恢复的正文。在 `manifest.json` 的 `provider_sources` 中按 `provider_index` 找到对应库，再用 `provider_function` 或 `resolver_function` 查找 `definitions[].function`。例如，首个候选库的第 3 号函数写入 `provider_0/function_3.pseudo.c`。`targets` 列出该库内依赖的函数编号。`unavailable` 列出无法完整恢复的候选入口。对其中有可读正文的入口，按函数编号查找同库的 `readings[].path`，例如 `provider_0/function_3.reading.txt`。阅读文件标明拒绝原因和已知边界，不可执行，调用效果未知。`scope=entry_region` 表示只恢复了入口片段，`jump_boundaries` 列出未执行的跳转。各库的函数编号和机器状态独立，解析器正文只描述选择过程。检查命令不写文件，主映像的恢复计数和退出状态不受候选恢复失败影响。

默认保护平台寄存器 X18。若已确认目标程序及其调用边界允许把 X18 用作易失临时寄存器，可指定 `--target-profile arm64+x18-scratch`。该后缀放在指令扩展之后，例如 `linux-arm64+cssc+x18-scratch`。显式配置需列出所需的指令扩展。单凭 Linux 或 ELF 标记无法确定 X18 的用途。

共享库导出装载入口表时，命令行 JSON 和 `manifest.json` 都包含 `loaded_entry_coverage`。先按 `strict` 和 `refused` 区分是否生成严格源码，每组再按下表互斥计数。两组分别合计为 `written` 和 `refused`。同一函数可以同时有严格源码和机器状态入口，不能将两者数量相加。

| 字段 | 该范围可用的装载入口 |
| --- | --- |
| `loaded_dispatch` | 当前配置的完整开放适配器或状态叶函数 |
| `loaded_prefixes` | 当前配置下执行到交接或异常为止的前缀 |
| `loaded_leaves` | 当前配置下独立核验的严格叶函数机器状态入口 |
| `profile_only` | 仅在另一指令配置下提供机器状态叶函数，详见 `loaded_profile_leaves` |
| `none` | 未导出以上入口，仍可查看该范围的诊断与阅读结果 |

反编译清单中的 `entries[].versioned_symbols` 列出函数关联的动态符号序号、名称、版本、非默认标志和弱绑定。同址别名共享正文，版本仍逐一记录。非默认符号也可能没有版本名。版本表核对失败时，清单通过 `module.diagnostics.incomplete_versions` 标记缺口。

`arm64+sve` 可恢复 `CNTB/CNTH/CNTW/CNTD` 与 `RDVL` 标量查询、以通用寄存器为目的的 `ADDVL/ADDPL`、标量 `INCB/H/W/D` 和 `DECB/H/W/D`。非流式谓词操作包括初始化、`PTEST`、基础 `CNTP`、布尔逻辑和 `ZIP/UZP/TRN` 排列。生成代码依赖目标执行上下文提供经检查的 SVE 向量长度；谓词使用独立的 P 寄存器。动态写 SP、未列出的 SVE 指令和 SME 流式模式不在上述范围内。

ELF 导出要求新目录。`manifest.json` 区分已恢复和拒绝的函数；不保证还原原始类型和源码。未支持的变体调用约定不按普通 AAPCS64 恢复。ABC 专用的 `--shard`、`--entities`、`--workers`、`--performance-summary` 等选项不能用于 ELF。覆盖边界和测试要求见[多制品规格](docs/design/native-artifacts.md)与[统一入口和版本验证](docs/design/unified-frontend-phi.md)。

严格恢复失败时，可从 `manifest.json` 的 `reading.path` 打开非执行伪源码。若有 `reading.exception_boundary`，该片段只展示从入口沿正常路径可达的代码。调用抛出或操作发生故障时，阅读到此为止。异常处理、清理及恢复执行没有展开。这些片段标为 `partial`，原始拒绝原因保留在 `refused`。

若共享表还提供 `entry_follow`，可用 `jump_table_N_follow(current, bias, read_register, advance)` 从真实停止点连续跟踪。每次跳转由宿主核对并执行。可选的 `prefix_cases` 文件提供目标入口分派，引用现有片段。遇到未匹配、宿主拒绝或控制已离开时结束跟踪。接口约定和用例见[多制品设计](docs/design/native-artifacts.md#跨入口片段的连续跟踪)。

普通间接跳转的 `exit_frame` 描述入口到该出口的栈、保存寄存器和返回地址状态。共享表提供 `entry_handoff` 时，在对应入口片段实际停止后，调用 `jump_table_N_handoff(source, at, bias, read_register)`。依次传入清单 entries 的零基下标、函数内字节偏移、映像装载偏移及读取停止状态寄存器的函数。命中仅表示目标与另一物理函数入口一致。未命中时保留原跳转，不执行目标函数。

对于带有 `jump_lookup` 的共享分发表，可以从 `jump_landings` 查看候选地址所在的函数及字节偏移。配套的 `jump_table_N.inc` 查询函数接收跳转时实际目标寄存器的值、同一映像的装载偏移和当前加载的索引上界。只对有上界且未经指针认证的对应跳转使用。返回 `known=false` 时保留未决跳转。该查询不执行跳转，偏移为零也不能单独证明尾调用。

共享映像的 `dispatch_tables[].initial_code_slots` 列出具有普通相对重定位证据的索引及初始目标链接地址。查询一个跳转点时还需按该处的 `index.upper_inclusive` 筛选。缺失槽位仍为未知。地址落在可执行段内不能单独证明其为指令边界、函数入口或运行时目标。

固定映像中的索引间接调用如果通过了目标和调用帧检查，可以在 `guarded_dispatch.path` 查看带运行时检查的函数体。`guarded_dispatch.dispatch_table` 引用候选来源。执行到调用点时检查实际加载的地址，未命中则停在调用前。该片段保留严格拒绝记录，不能作为完整可调用函数使用。

清单中的 `target_load.dispatch_table` 是当前映像 `dispatch_tables` 的零起始下标。相同下标便于查找共享分发表的调用或跳转。带 `requires_bias_multiple_of` 的组只在装载偏移满足对齐条件时共用链接坐标。若有 `initial_callback_table_va`，可按该地址查询 `callback_tables` 的文件初值，运行时仍可能改写表项。

索引加载还可能给出 `target_load.table_base` 和 `index.upper_inclusive`。例如 `align_down(pc(+28), 4096) + 352` 以函数内偏移 28 字节处指令的运行时地址为准。索引上界 4095 仅表示索引不超过该值，不能据此读取 4096 项或认定实际目标已知。

对于间接调用或跳转，若 `entry_region.transfers[].target_load` 存在，可以用其中的 `byte_offset` 定位目标地址的加载指令。入口片段注释中的寄存器值取自那次加载。即使之后寄存器或内存发生变化，也不应重新读取。该证据不能确定最终调用了哪个函数。

若有 `reading.environment_boundary`，`normal_resume_of(...)` 只描述环境请求恢复到下一条指令的路径。请求类型区分监督调用、虚拟机管理程序调用、安全监控调用和调试暂停。后续从新状态读取寄存器、标志和内存，不假设调用成功或寄存器保持不变。间接调用目标为零寄存器时，阅读视图显示目标值 `0ull`，不推断该地址可执行或必然发生故障。

部分阅读文件会在已验证路径的边界停止。清单中的 `reading.instruction_boundaries` 列出指令偏移与原因。`s.incomplete_before(offset)` 表示尚未执行该位置的指令，`s.incomplete_taken_edge(offset, displacement)` 表示条件已成立，跳转目标超出已知范围。位移以分支指令为基准，单位为字节。此类输出只计入 `partial`。

已链接 ELF 的部分函数在调用或跳转处缺少完整控制流证据。此时可在清单的 `entry_region` 中查看独立验证的入口片段（`.entry.inc`）、覆盖的指令数和相对入口的停止字节偏移。片段中的 `s.incomplete_before(offset)` 表示执行在该指令之前停止。原函数仍列为 `refused`，只生成片段时退出码为 3。汇总中的 `entry_regions` 是拒绝项的子集，不能与 `written` 合计为恢复成功数。

动态 ELF 的 `inspect --json` 和导出清单共享 `module` 字段。`name` 是声明的共享库名，`needed` 按原顺序列出直接依赖，`undefined_symbols` 保留未定义动态符号的索引、名称、种类和弱绑定标记。声明不保证运行时绑定，缺少可靠的名称或表范围时检查 `module.incomplete`。

## 输出文件与后缀

默认在输出目录中直接生成源码。**后缀表示导出的代码形式**，不能据此确定原文件的扩展名或恢复是否完整。

| 源码后缀 | 含义 |
| --- | --- |
| `.mjs` | JavaScript ES 模块，使用 `import`、`export` 等模块语法 |
| `.cjs` | JavaScript CommonJS 模块，常见 `require()` 和 `module.exports` |
| `.js` | 按普通 JavaScript 脚本恢复，使用脚本的全局作用域 |
| `.ets` | 按 ArkTS 语法输出，例如包含延迟导入的模块 |

使用 `abcd d app.abc -o output --debug-artifacts` 时，源码放在 `sources/` 下，另有以下辅助文件。

| 路径 | 用途 |
| --- | --- |
| `manifest.json` | 导出清单。按记录查看恢复状态、文件路径和失败原因 |
| `dependencies.json` | 按记录列出静态模块请求，保留原始路径、可确认的包名、版本及延迟加载标志 |
| `records/*.record.json` | 记录、方法、注解、调试作用域、形参和虚拟机签名 |
| `records/*.d.ts` | TypeScript 声明形式的结构摘要，不含函数体，类型和签名可能不完整 |
| `positions/*.entry-positions.json` | 记录入口的字节码与导出源码位置对照 |
| `positions/*.method-positions.json` | 方法级位置对照，仅覆盖已建立映射的部分 |

清单中，`source` 指向完整恢复的源码，`approximate_source` 指向近似恢复的源码，`incomplete_source` 指向部分恢复的源码。三者使用相同的后缀规则。

位置映射中的 `begin`、`end` 指向导出源码。有调试行号时，`original` 提供原始方法、字节码位置、行和列。按 `method` 和 `pc` 可在对应记录的 `methods[].debug.scopes.positions` 中查到原始文件。行列沿用 ABC 的计数方式。

`dependencies.json` 用 `entity` 关联 `manifest.json`。标有 `bundle_descriptor_required` 的请求仍需加载器确认归属。动态计算的导入路径可能不在清单中。

### 文件路径和来源注释

规范化记录名 `&demo/src/A&1.0` 导出为 `demo/src/A.mjs`，不在目录或文件名里保留版本号。同一模块有多个版本且路径重合时，文件名会追加类似 `~r0000007b` 的记录偏移，避免覆盖。普通名称中的 `&` 和 `%` 仍分别转义为 `%26` 和 `%25`。

每份反编译源码的开头都会标注生成它的工具版本、构建提交和输入 ABC 的格式版本。工具信息与 `abcd --version` 一致。包名、版本和原始文件名等信息只在 ABC 中有依据时显示。以下是示例。

```js
// Decompiled with: abcd 1.0.4 (0123456789ab)
// ABC version: 12.0.6.0
// Package: "demo"
// Package version: "1.0"
// Source file: "src/A.ts"
// Source language: "TypeScript"
// Module: "demo/src/A"
```

`Package` 可用于识别所属应用包或 SDK 包。`Entry` 表示入口，`Bundle` 表示应用包标识。运行时包名或模块版本与内嵌信息不同时，另列 `Runtime package` 或 `Module version`。导入某个 SDK 只能证明依赖关系。包版本和 ABC 格式版本均不能直接用来判断系统 SDK 的 API 级别。

`Source language` 根据原文件后缀标记。调试信息可用时，形参、局部变量和闭包优先使用有绑定依据的名称。冲突或缺失时会生成安全名称。原始类型与签名可在 `methods[].debug.formals` 和 `methods[].vm_signature` 中查看。`annotations` 保留 ABC 注解及成员的原始标签和值位，部分值是实体引用。工具不会凭这些信息生成可能改变执行行为的装饰器。

## 反编译常用选项

| 选项 | 用途 |
| --- | --- |
| `-j, --workers <n>` | 指定正整数计算线程数，可超过硬件线程数，实际数量不超过选中记录数。调度和源码写入各有一个独立线程 |
| `--cpu-policy <mode>` | 默认 `auto`。支持 `balanced`、`performance` 和 `efficiency` |
| `--debug-artifacts` | 同时输出 `manifest.json`、结构信息和源码位置映射 |
| `--json` | 将结果以 JSON 写到标准输出，诊断写到标准错误 |
| `--require-complete` | 要求至少一份完整源码，且没有部分恢复、近似恢复或缺失源码的记录 |
| `--performance-summary` | 输出包含阶段耗时、缓存命中和线程调度情况的 JSON 汇总 |

```sh
./abcd d app.abc -o output -j 8 --performance-summary > timing.json
```

默认 `auto` 由操作系统调度全部线程。未指定 `-j` 时使用可用逻辑处理器数，至少 1 个，不为协调和异步写入扣减计算线程。可用 `performance.source_submit_wait_ns` 和 `performance.source_blocked_submissions` 查看等待写入队列空位的总纳秒数和次数。

多线程反编译按 Record 内的方法字节码总量分档。识别到两类核心时，性能组从大任务端领取，能效组从小任务端领取。任一空闲线程可直接领取剩余任务。预读命中放在最小档。同档内不精排，运行中的记录由原线程完成。`performance.record_schedule` 和 `performance.record_schedule_wall_ns` 分别报告调度方式和分档耗时。

显式选择 `balanced`、`performance`、`efficiency` 时，仅对计算线程请求混合、性能核或能效核调度，默认并发数使用对应的物理核数。无法区分时按可用逻辑处理器数调度。Linux 使用 CPU 亲和性，Windows 使用 CPU Sets，macOS 使用 QoS 偏好。协调和写入始终沿用系统调度。`performance.cpu.mechanism` 表示采用的系统接口，`*_workers` 和 `*_claims` 统计队列分组及其领取数，不能用于判断物理核驻留位置。

默认会在本机缓存完整恢复的源码。测量完整重算耗时或不希望写入磁盘缓存时，将环境变量 `ABCD_CACHE_DIR` 设为 `off`。更多选项见 `abcd d --help`。

**退出码**　`0` 表示命令成功，默认允许部分或近似恢复。`1` 表示运行失败，`2` 表示参数错误，`3` 表示没有导出源码或未满足完整性要求。自动化任务可结合 `--json --require-complete` 检查结果。

### 查看失败和拒绝的 Record

```powershell
.\abcd.exe d app.abc -o output --json > summary.json 2> diagnostics.log
(Get-Content -Raw summary.json | ConvertFrom-Json).recovery
Select-String -Path diagnostics.log -Pattern '"source_failure_domain"|"source_status"'
```

默认文本中的 `without source` 和 JSON 的 `recovery.without_source` 表示未生成源码的记录数。`counts.skipped` 还包含只提供结构的 `structural_only` 记录。`incomplete` 和 `approximate` 均已有源码。

普通 `d --json` 导出会在标准错误中逐行报告不完整记录。查找 `"source_status":4`，用 `entity` 和 `incomplete_source` 定位记录和文件。若存在遗漏成员，`source_omitted_members` 列出相关方法、可用的字节码位置及原因。仅标记为近似的记录不会单独输出此诊断。

在普通 `--json` 导出的诊断中，按 `entity` 和 `planned_source` 定位记录。`source_failure_domain` 为 `route_refusal` 时查看 `source_failure.class` 和 `reason`，为 `record_program` 时查看 `source_error` 和 `source_causes`。日志也可能包含进度或警告。启用 `--debug-artifacts` 后在输出目录的 `manifest.json` 查看逐条结果。

## 从源码构建

GitHub Actions 对所有分支推送中的每个提交分别构建 Windows x64、Linux x64、Linux ARM64 和 macOS ARM64，制品按提交号区分。支持手动选择平台和源码版本。普通推送不发布版本，标签推送不重复构建。流水线默认启用 PGO。每个平台使用[项目自建用例](tests/tools/release_pgo.py)训练，再用优化后的程序复验输出。Linux 使用 Clang、llvm-profdata 和 LLD ThinLTO，Windows 使用 MSVC。普通本地构建默认关闭 PGO。

在 Linux 或 macOS 的 Git 主工作树中，准备 C++20 编译器、CMake 3.20+、Python 3、Ruby 3.2.3、OpenSSL 3.0+ 和 zlib 开发库。以下命令下载固定版本的 ISA 和 JSON 依赖，构建 Release 版并运行命令行测试。

```sh
deps="$HOME/.local/share/abcd/dependencies"
python3 tools/fetch_build_inputs.py "$deps"
python3 tools/artifacts.py build release -- \
  -DABCD_ISA_ROOT="$deps/runtime-core/isa" \
  -DABCD_JSON_ROOT="$deps/json"
artifacts/build/release/abcd --version
ctest --test-dir artifacts/build/release -R '^abcd_cli_test$' --output-on-failure --no-tests=error
```

`tools/artifacts.py build` 默认使用可用处理器数量的一半，向下取整且至少为 1。优先使用 `nproc`，未安装时使用系统报告的逻辑处理器数。显式 `--jobs` 优先于 `CMAKE_BUILD_PARALLEL_LEVEL`。构建和测试预设沿用 CMake 与 CTest 的并发设置。在 Linux 终端中可用以下命令设置两者的默认值。CTest 仍遵守串行标记和资源锁。

```sh
jobs=$(( $(nproc) / 2 ))
if [ "$jobs" -lt 1 ]; then jobs=1; fi
export CMAKE_BUILD_PARALLEL_LEVEL="$jobs" CTEST_PARALLEL_LEVEL="$jobs"
```

所有构建默认开启资源诊断。方法耗时和进程峰值内存超出基线时告警并继续执行。
使用 `--performance-method <十进制方法偏移>` 跟踪单个方法，标准错误流中的
`method_wall_ns` 表示该方法累计耗时（纳秒）。内存只按进程报告。
发布时可单独构建关闭诊断的版本。

```sh
python3 tools/artifacts.py build release-lean -- \
  -DABCD_RESOURCE_DIAGNOSTICS=OFF \
  -DABCD_ISA_ROOT="$deps/runtime-core/isa" \
  -DABCD_JSON_ROOT="$deps/json"
```

CMake 会缓存开关。复用同一构建目录时传入 `-DABCD_RESOURCE_DIAGNOSTICS=ON` 可重新开启。
关闭范围和保留的校验见[资源基线](docs/design/export-timing.md#资源基线)。

[依赖说明](docs/reference/dependencies.md) · [Windows 构建流程](.github/workflows/build-abcd.yml) · [恢复进度](docs/design/source-recovery/status.md) · [本地回归](tests/corpus/README.md)

### 回归测试依赖

配置测试构建时，CMake 从 `DEVECO_SDK_HOME`、`OHOS_SDK_HOME` 或 DevEco Studio 的常用安装位置查找 SDK。可传入 `-DABCD_TEST_SDK=<openharmony 目录>`，也可以单独指定 `-DABCD_ES2ABC=<编译器>` 和 `-DABCD_SDK_TYPESCRIPT=<typescript.js>`。WSL 可使用 Windows 默认安装目录下的编译器和解析器。单独的编译器只用于独立回编测试。

要求原始工具摘要的用例使用固定版本的工具。可以用环境变量 `ABCD_PINNED_ES2ABC` 和 `ABCD_PINNED_DISASM` 指向对应原件。摘要不符时测试失败。缺少可选工具时，使用 `ctest -V` 查看跳过原因。同一 Python 测试套件中不依赖该工具的测试仍会运行。

依赖外部应用的测试使用 `external-samples` 标签。用 `-DABCD_APP_SAMPLES=<applications_app_samples 目录>` 指定样本位置，默认使用仓库下的 `samples/applications_app_samples`。缺少文件时标记为跳过。已有文件损坏、输出不一致或进程出错仍算失败。

```sh
ctest --test-dir artifacts/build/release -LE external-samples --output-on-failure
ctest --test-dir artifacts/build/release -L external-samples -V
```

## 版权与许可

Copyright 2026 sunxingxing

除另有声明外，本项目按 [Apache License 2.0](LICENSE)（`Apache-2.0`）授权。第三方代码保留各自的许可条款，详见 [NOTICE](NOTICE) 和 [LLVM 例外条款](docs/licenses/llvm-19.1.7.txt)。
