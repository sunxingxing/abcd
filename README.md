# ABC Decompiler

[GitHub Actions 构建与下载](#github-actions-构建与下载) ·
[源码恢复状态](docs/design/source-recovery/status.md)

2026-10-26：源码恢复只以 `language_source_v10` 为目标。省略语言选项与
`--language-source` 完全等价；制品和 receipt 仍发布精确版本名。
`--language-arithmetic`、`--language-numeric`、`--language-constructors`
已移除，任何组合/顺序均在文件访问前报 typed usage error。此变更选择既有 V10，
不新增语言前提；底层 pinned-runtime 分析事实保持原义。历史 Source V1–V10
身份与前提谓词保留，旧 receipt 不会被静默升级。

C++20 项目，目标是从动态 ABC 恢复语义可信的 JS/TS/ArkTS，并为每个 record
分别输出文件。参考版本固定为官方 `OpenHarmony-v7.0-Release`，旧版 ABC 仍在范围内。

**当前已有受证明的局部源码输出，但尚不能完整反编译动态语料。**
读取、分类、元数据索引、方法体解码、普通控制流及异常派发映射已覆盖本地动态语料；
record 结构和部分函数体可输出源码。解码、方法体源码准入与整个 record 的行为等价
是不同验收层级，不能互相替代。

## 导出反编译源码

```bash
abcd d app.abc                            # 导出到 ABC 旁边的 app.abc_YYYYMMDD_HHMMSS_ffffff/
abcd d app.abc -o app-source -j 8          # 指定输出目录和并发数
abcd inspect app.abc                      # 查看 ABC 类型、版本和字节数
abcd d app.abc -o app-debug --debug-artifacts
abcd d app.abc -o app-ci --json --require-complete
abcd --help                               # 查看所有子命令及其选项
abcd d --help                             # 只查看反编译选项
abcd --version                            # 查看构建版本
```

`d` 是 `decompile` 的简写。该命令默认只写源码，并自动选择最多 8 个 worker。默认目录使用完整输入文件名和本地时间，精确到微秒，例如
`modules.abc_20261210_224508_123456`；无扩展名或其他扩展名也原样保留。
默认或 `-o` 指定的目录已存在时，追加随机字符串创建新目录，不覆盖原目录。
程序从开始写入就使用最终目录并显示其路径；可以在反编译途中打开生成文件。
结束时不重命名目录，失败或中断也不删除已生成文件。目录出现不代表任务已经完成，
应检查退出码、最后的汇总和各文件的恢复状态。需要记录清单、结构和源码位置映射时，
添加 `--debug-artifacts`。路径含空格时用引号包住，文件名以短横线开头时可用
`--`，例如 `abcd d -- -app.abc`。

Windows 支持含中文的输入文件、输入目录和输出目录。PowerShell 示例：
`./abcd.exe d "./输入 目录/应用.abc" -o "./输出 目录/源码"`。

源码使用无 BOM 的 UTF-8。字符串中的常用汉字、中文标点、扩展汉字和 📏 等表情符号直接显示。
控制字符、行分隔符和未配对的 UTF-16 代理码元保留转义。`void 0` 是合法的 JavaScript 表达式，
即使当前作用域有名为 `undefined` 的变量，它也会得到真正的未定义值。

`decompile` 和 `inspect` 均支持 `--json`，标准输出为一份 JSON，诊断写到标准错误。
正式 `decompile` 命令的 `recovery` 对象在普通和调试模式使用同一组字段。
`selected` 是选中的 record 数，`complete`、`incomplete`、`approximate`、
`structural_only`、`without_source` 五项的总和等于它。`structural_only` 表示
没有方法且没有源码入口的结构记录，例如编译器的内部注解。`without_source`
涵盖其余未发布源码的记录，包括路径、模块上下文或恢复失败。已有脚本可以继续
使用 `abcd INPUT.abc OUTPUT_DIR` 和原有的 JSON `counts`。

| 退出码 | 含义 |
| --- | --- |
| `0` | 命令执行成功。默认导出允许部分恢复、近似恢复或缺失源码。 |
| `1` | 命令未能正常运行，例如无法读取输入或写入输出。 |
| `2` | 正式命令的参数错误。 |
| `3` | `decompile` 没有恢复出源码，或 `--require-complete` 检测到源码不完整、近似、缺失或没有完整源码。已恢复的文件仍会保留。 |

没有任何源码时，`decompile` 会说明原因并保留空输出目录，JSON 的 `output` 仍是
实际目录。JSON 模式在标准错误中先发送 `export_started` 事件及该路径，标准输出仍是一份最终结果。指定 `--debug-artifacts` 时仍可在输出目录中查看 `manifest.json`。
严格检查应用于本次选中的记录，纯结构记录允许保留。`inspect` 的类型判断可帮助确认输入格式。

查看耗时可运行 `abcd d app.abc -o app-timing -j 8 --performance-summary`。
结果中的 `performance` 包含整文件准备、导出总时间、写盘等待、调度耗时、各方法
阶段和最慢的 12 条实际恢复记录。计时会使用已命中的缓存，命中记录无需重新恢复。
要测完整重算，把环境变量 `ABCD_CACHE_DIR` 设为 `off`。

普通 `decompile` 会在本机用户缓存目录保存通过验证的完整 record 源码。同一 ABC
与同一构建再次导出时可以复用，`--json` 中的 `record_cache_hits` 给出命中数。
调试制品、单方法追踪和指定 Ark 宿主上下文时重新恢复。`ABCD_CACHE_DIR` 可指定绝对
缓存路径，设为 `off` 可关闭磁盘缓存。缓存使用固定槽位替换，保留上限约为 2 GiB。
同一 ABC 的工作线程共享文件索引、常量池和可复用的只读方法体。控制流证明按当前
图版本复用，源代码恢复需要改写的中间状态由各工作线程持有。

### 本机产物目录

本机使用 `tools/artifacts.py` 构建和反编译。主工作树及其 Git worktree 共用
`artifacts/build/` 和 `artifacts/decompile/`。命令结束后检查对应目录的磁盘占用，
上限分别为 **5 GB** 和 **100 GB**，均以十进制字节计。

```bash
python3 tools/artifacts.py build release -- -G Ninja -DBUILD_TESTING=OFF
python3 tools/artifacts.py decompile samples/big.abc big-run -- --workers 8
python3 tools/artifacts.py clean
```

`build` 默认生成 `abcd`（CMake 目标 `abc_structure`），通过 `--target` 选用其他目标。构建目标如果
需要指定本地依赖路径，用 `--` 传入已有的 CMake 配置参数。反编译输出按任务名保存，
额外参数由 `--` 传给反编译器。

超限时从最旧的闲置产物开始清理，优先保留刚完成的结果。如果单个结果已超过
上限，则删除该结果并返回错误。需长期保存的交付物请移到归档目录。旧 `build/`
和 `out/` 目录保留历史证据和交付物。直接调用 CMake 或 `abcd` 写入
受管目录后，可用 `clean` 应用同一规则。
需要排查反编译结果时，添加 `--debug-artifacts`。此时 `sources/` 存放同一份源码，
`positions/` 存放字节码与源码位置映射，`records/` 存放原始模块元数据及结构声明，
`manifest.json` 记录每条 record 的输出路径与状态。独立运行需要清单的回归脚本时可设
`ABCD_DEBUG_ARTIFACTS=1`，CTest 已为这些回归启用该环境设置。

无初始化守卫的普通具名导入读取可输出为 JavaScript 的实时导入绑定。源码在
读取处标记「近似恢复」，说明 JavaScript 提前读取时会抛出 `ReferenceError`。
已验证的普通词法绑定也可用于默认近似恢复，源码会标明依赖该假设的位置。
调试清单用 `approximate_source` 和 `source_status=5` 标识近似恢复，
用 `incomplete_source` 标识存在源码缺口的产物。

源码恢复覆盖迭代器提前退出时的关闭与 `finally` 清理。异步生成器的显式
返回若依赖 Ark 的 Promise 结算规则，会自动输出 `.ets`。这些路径分别使用
O0 和 O2 字节码做行为对照，验证范围见 [源码恢复状态](docs/design/source-recovery/status.md)。

独立 Bundle 的模块字段可能依赖 Ark 加载时使用的描述符。已确认宿主把 ABC 作为
未命名的普通缓冲区传给锁定版本的 Ark 时，可传 `--bundle-anonymous-buffer`。
已从宿主取得确切描述符时，可传 `--bundle-descriptor VALUE`。这些前提都来自
加载器，移动后的本地文件路径不会自动成为描述符。

对于未限定部署模块和 bundle 的 normalized OHMURL，源码显示其包路径或原生库名。
例如 `@normalized:N&&&@alipay/antcube/Index&1.0.260312161853` 显示为
`@alipay/antcube/Index`。该路径来自编译后的模块请求，原项目的别名、相对路径写法
和依赖锁定信息可能需要原工程配置才能确定。调试元数据保留原始静态请求。
同一模块的不同静态请求如会缩写成相同路径则保留原文。

### Ark 宿主绑定

供 Ark 宿主执行的源码可以通过 `--host-iterator-bindings` 保留原始迭代和异常语义。
按迭代器获取、迭代结果对象检查、显式接收者调用的顺序传入目标 realm 中的不可变词法绑定名。

```bash
abcd decompile input.abc -o output -j 8 \
  --host-iterator-bindings arkAcquireIterator arkCheckIteratorResult arkCallReceiver
```

执行前由宿主安装对应的 Ark 操作。源码中的调用会引用这些名字。调试模式的
`manifest.json` 会逐 record 列出实际使用的 `host_operations`。在 `runtime.esm.mjs`
和 `cssStyleDeclaration.mjs` 中，`cssText` 遇到数组写入抛错会传播原异常并跳过迭代器
关闭。直接使用默认导出会保留无法用语言语法精确表达的缺口。
[迭代与接收者调用契约](docs/design/source-recovery/exception-control.md#explicit-iterator-operations-at-the-source-boundary)

## 鸿蒙参考源码

三个官方参考仓库以 submodule 放在 `references/openharmony/arkcompiler/` 下：
`runtime_core`、`ets_runtime`、`ets_frontend`。均固定到 `OpenHarmony-v7.0-Release`
tag 对应提交，与 [版本锁定文件](docs/reference/openharmony-v7.0-release.lock.json) 一致；
不跟踪移动分支。首次获取或切换本项目提交后执行：

```sh
git submodule update --init --depth 1
```

这些是参考源码，不代表已构建完整鸿蒙工具链。使用本地 submodule 的 ISA 时，可传入
`-DABCD_ISA_ROOT="$PWD/references/openharmony/arkcompiler/runtime_core/isa"`；
其他构建依赖仍按下文配置。

## 构建与测试

### GitHub Actions 构建与下载

[Build abcd](https://github.com/sunxingxing/abcd/actions/workflows/build-abcd.yml?query=branch%3Afeat%2Fabc-foundation)
为 `feat/abc-foundation` 构建以下 Release 命令行制品。打开目标提交的成功运行，
在 **Artifacts** 下载对应平台的包，解压后运行 `abcd --version` 或 `abcd.exe --version`。

| 平台 | Actions 制品 | 包内可执行文件 |
| --- | --- | --- |
| Linux x86（i686，ELF32） | `abcd-linux-x86` | `abcd` |
| Linux ARM64（AArch64，ELF64） | `abcd-linux-arm64` | `abcd` |
| Windows x86（Win32，PE32） | `abcd-windows-x86` | `abcd.exe` |

Linux 任务检查 glibc 2.34 ABI 上限，并在 glibc 2.34 环境执行打包后的
反编译冒烟测试。Windows 任务验证 PE32 架构和打包后的反编译。各任务也执行
相应的定向 CTest。

流水线缓存固定版本的 ISA 和 JSON 输入、Linux 的 Ruby 和 OpenSSL 安装目录，
以及 Windows 的 vcpkg 二进制包。三个目标分别用 sccache 复用未变化的 C++
编译结果。首次运行需要填充缓存，后续可在构建日志中查看 `Cache hits` 和
`Cache misses`。每次都会重新链接并检查版本号、测试和打包。

源码和构建配置的变更会触发流水线。只更新 README 等文档时，可在 Actions
选择 **Run workflow**，或使用以下命令手动构建当前分支。

```sh
gh workflow run build-abcd.yml --ref feat/abc-foundation
```

### 本地构建

环境：Linux/POSIX、CMake 3.20+、C++20 编译器、Ruby 3.2.3、OpenSSL 3、zlib；集成测试还使用
util-linux 的 `prlimit` 验证继承的内存限制。
nlohmann/json 使用已固定的本地参考仓，并在配置时验证头文件 SHA-256，见
[依赖说明](docs/reference/dependencies.md)。默认路径为相邻的
`../arkruntime/third_party/json`，可通过 `-DABCD_JSON_ROOT=...` 指定相同版本的位置。
ISA 枚举及格式表通过固定版本的上游 Ruby API 生成，默认参考路径为
`../arkruntime/arkcompiler/runtime_core/isa`，可通过 `-DABCD_ISA_ROOT=...` 指定。

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release -j 4
ctest --test-dir build/release --output-on-failure
```

### 固定源码回归

普通源码开发使用独立的 `source-regression` preset：Debug 调试信息、`-O2` 优化和
开启的断言，保留原固定 65 项的所有生成、独立执行、变异和预算检查；不是全项目测试。
首次配置需要与原构建相同的 pinned ISA/JSON、Ruby、Node 和 paired corpus 路径：

```sh
cmake --preset source-regression \
  -DABCD_ISA_ROOT=/path/to/runtime_core/isa \
  -DABCD_JSON_ROOT=/path/to/json \
  -DRuby_EXECUTABLE=/path/to/ruby-3.2.3 \
  -DABCD_NODE_EXECUTABLE=/path/to/node \
  -DABCD_PAIRED_CORPUS_ROOT=/path/to/samples/abc_with_code
cmake --build --preset source-regression
ctest --preset source-regression
```

配置存放在 `artifacts/build/regression`，不会改动已有普通 Debug 构建。后续使用后两条命令；
编译时间与回归执行时间分别记录。原名单见 [source-regression.json](tests/source-regression.json)，
缺少注册测试会在配置时失败，不能静默缩小名单。两个固定工作槽及原 fixture 截止/预算
保持；每轮重新生成源码，不以旧生成缓存替代执行。当前支持 Clang/GCC 配置；本次实测
平台及结果见 [状态入口](docs/design/source-recovery/status.md)。这不自动恢复暂停的全套或RSS验证。

## 分类清单

```sh
build/release/abc_scan tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc \
  paired /Users/sun/abcd/samples/abc_with_code
```

实际语料目录为 `~/sample/`，不是 `~/samples/`。扫描器只读取 ABC，不读取配套源码。
首次扫描分类并写入清单；之后流式重算文件指纹，复用相同 SHA-256、检测规则版本
的结果。静态 ABC 的证据已写入 [abc-index.json](tests/corpus/abc-index.json)。
未知、损坏和静态分类分开记录，不以解析失败推断静态。

选中的 corpus ID 会以当前目录快照替换，其他 ID 的记录保留；路径更新、内容变化、
规则版本变化均不会盲目沿用旧路径记录。锁冲突会明确失败，不覆盖另一扫描会话。
替换前失败保留旧清单；替换完成后若目录同步失败，返回 `kCommittedNotDurable`，
表示新清单已可见但持久性未确认，不承诺回滚。

Linux CLI 使用 1,500,000,000 字节的虚拟地址空间上限，并报告峰值 RSS。更低的
继承限制继续生效。当前扫描器无子进程。

## Record 与方法索引

```sh
build/release/abc_index tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc \
  paired /Users/sun/abcd/samples/abc_with_code
```

索引器核对清单中的文件哈希及检测规则版本，直接跳过已确认的静态文件；内容变化
会报错，需先重新运行分类扫描。输出 JSON 包含每个文件的索引结果、record/方法
数量、方法体字节数和进程峰值 RSS，不写入或改动输入 ABC。

每次只构建一个文件的元数据索引；函数指令保留在文件中，索引只保存位置与长度。
区域引用通过有序区间查询，方法归属从 class 内联成员序列和区域引用交叉校验。
索引工具沿用 CLI 的进程内存上限。

## 方法解码与普通控制流

```sh
build/release/abc_decode tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc paired /Users/sun/abcd/samples/abc_with_code
build/release/abc_flow tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc paired /Users/sun/abcd/samples/abc_with_code
```

解码保留强类型操作数、原始数值位模式、分支目标以及有序异常范围与处理器。
构图保留不可达代码和条件分支的两个结果，生成器恢复边与普通顺序边分别表示。
异常范围边界会分块，但普通图不含异常派发边，不可用于直接证明完整函数语义。

验证工具顺序处理文件和方法，同时只保留一个方法体及其图；输出 JSON 流式记录
每个文件的计数和所有方法失败位置，不截断诊断。源码导出按进程检查峰值 RSS，
所有 worker 和文件缓存合计上限为 1,500,000,000 字节。Linux 另设地址空间上限。
macOS 和 Windows 通过检查点读取进程峰值，发现超限后停止。函数超过 1 秒告警，
超过 2 秒停止当前函数。record 不再按估算字节累计扣费，部分底层分析仍有旧额度检查。

## 异常派发映射

```sh
build/release/abc_exceptions tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc paired /Users/sun/abcd/samples/abc_with_code
```

该阶段按固定版本动态解释器的规则，选择文件顺序中第一个覆盖当前 PC 且有 catch
的 try，再选择其中第一个处理器；不按嵌套深度或 catch 类型重排。半开区间映射
与普通图分开保存，只回答异常已经发生时的本地目标。没有本地目标表示向调用者传播。
覆盖指令数不表示可抛异常的指令数；异常发生前的精确寄存器状态仍需后续分析。

该验证器不读配套源码，
不生成占位函数，也不把静态跳过计作动态反编译成功。

## 常量引用验证

```sh
build/release/abc_references tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc paired /Users/sun/abcd/samples/abc_with_code
```

该阶段在方法解码、普通图和异常派发验证后，按实体角色和池索引去重解析引用，
并读取指令直接引用的字符串和字面量缓冲区。方法引用目前仅验证实体范围，
嵌套字面量及其内部引用不递归加载；通过检查不表示调用目标或源码语义已验证。
计数按方法累计，同一实体跨方法出现会重复计数；失败方法可能贡献部分已验证计数。
同一 ABC 内，各 worker 共享区域槽、字符串和字面量的按需缓存。已读项在文件关闭
时统一释放。进程仍受同一 1.5 GB 上限约束。

## 模块元数据验证

```sh
build/release/abc_modules tests/corpus/abc-index.json \
  batch /Users/sun/abcd/samples/abc paired /Users/sun/abcd/samples/abc_with_code
```

该工具只运行字段、封装和模块元数据检查，不重复方法体分析。merged 文件按运行时
规则选择 record，检查模块请求、导入导出表及其字符串引用。bundle 文件按特殊类
发现单个运行时 record；含模块字段时须在 MANIFEST 前传入
`--bundle-descriptor VALUE`，VALUE 必须是运行时构造器收到的描述符，不能猜成
宿主路径。该值应用于本次命令的所有 bundle 文件；不同描述符应分批运行。
缺失所需描述符会返回非零状态，不作为成功或静态跳过。请求阶段表、JSON 内容语法、
跨模块绑定和源码行为等价尚未验证。

## 普通控制流支配树

普通控制流支配树可用 `abc_dominators` 验证，参数与 `abc_flow` 相同。
输出直接支配树构建数量、可达块数、算法操作计数及额外分配峰值；暂不包含异常边，
不能用该结果证明异常路径上的 SSA 或源码语义正确。

## Sanitizer

```sh
cmake -S . -B build/asan -DCMAKE_BUILD_TYPE=Debug -DABCD_BUILD_TOOLS=OFF \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined'
cmake --build build/asan -j 4
ctest --test-dir build/asan --output-on-failure
```

ASan 需要巨大的虚拟 shadow 映射，因此该配置验证库和扫描工作流，不启动具有
地址空间限制的 CLI。实际 CLI 的内存限制及峰值由普通构建单独验证。

## 进度与约束

- [项目规则](AGENTS.md)
- [总体设计](docs/superpowers/specs/2026-09-22-abc-decompiler-design.md)
- [语料分类验证记录](docs/validation/2026-09-22-corpus-ingestion.md)
- [Record 索引验证记录](docs/validation/2026-09-22-record-index.md)：402 个动态文件，
  281,067 个 record、5,486,254 个方法；索引阶段峰值 RSS 约 151MB。
- [方法解码验证记录](docs/validation/2026-09-22-method-decode.md)
- [普通控制流验证记录](docs/validation/2026-09-22-normal-flow.md)：全部动态方法通过
  编码与普通构图验证，尚不代表源码语义正确。
- [异常派发验证记录](docs/validation/2026-09-22-exception-dispatch.md)：所有动态方法
  通过派发映射及处理器基本块边界检查，峰值 RSS 约 150 MB。
- [直接引用验证记录](docs/validation/2026-09-22-direct-references.md)：全部动态方法
  通过引用范围及直接字符串/字面量解析检查，峰值 RSS 150,278,144 字节。
- [构造调用源码验证](docs/design/constructor-calls.md)：最新 900 文件探测中，402 个动态
  ABC 的 5,486,254 个方法有 1,500,536 个方法体准入源码输出；498 个已分类静态文件
  跳过，报告峰值 RSS 178,135,040 字节。该数字不代表完整 record 数或行为等价。
- 当前未过关：实例字段、全局声明、完整源码签名与函数体整合；精确异常状态、一般
  控制流结构化、历史版本源码语义和默认有界异步并行懒加载方法调度器也未完成。
  ISA 按上游 group 顺序推进；`constant object loaders` 已有类型化语义，但只有经证明
  的子集准入源码，下一组是 `iterator instructions`。

不得将汇编、占位函数或配套源码复制品作为最终结果。
