# 输入分类与回归

## 语料来源

仓库只收录公开示例的配置和自行编写的测试。公开示例使用相对仓库根目录的路径。
[配对索引](paired-index.json) 为配对验证保留独立的内容指纹。
[分组清单](source-cohorts.json) 区分开发、回归和留出用途。配套源码只能参与独立验证。

## 持久记录文件

`abc_scan` 在本地管理 `abc-index.json`。该文件不纳入版本控制。扫描器流式校验
内容指纹，并且只复用检测规则版本与指纹均有效的分类。更新一个集合时保留其他集合。
并发写入使用互斥锁和原子替换。静态输入保留类型化跳过原因，未知版本、损坏文件
和解码失败分别报告。只有当前分类结果可以决定后续处理范围。

```sh
python3 tools/artifacts.py build release --target abc_scan --jobs 8
artifacts/build/release/abc_scan tests/corpus/abc-index.json local "$INPUT_ROOT"
```

## 本地回归

依赖非公开输入的测试脚本、诊断报告和基线放在仓库外。需要额外回归时，
将 `ABCD_LOCAL_TEST_SUITE` 指向可信的本机 CMake 注册文件。文件通过 `add_test`
注册测试，与内置测试共用构建工具和诊断环境。指定的文件缺失时配置失败。
未配置时只注册仓库自带的测试。构建不会从输入目录查找或执行脚本。

```sh
python3 tools/artifacts.py build release --target abc_structure --jobs 8 -- \
  -DABCD_LOCAL_TEST_SUITE="$LOCAL_TEST_SUITE"
```

整包性能对照从环境变量 `ABCD_EXPORT_BASELINE` 指定的本地 JSON 读取
`sha256` 和 `counts`，执行前先校验输入指纹和基线文件总数。
仓库内的说明、断言、测试名和提交信息只描述通用语义及公开夹具，
不得写入非公开输入的名称、路径、标识符、指纹、内容片段和实测明细。

可选的清理路径验证通过环境变量 `ABCD_COMPLETION_PORTS_CORPUS_SAMPLE` 指定输入，
同时将 `ABCD_COMPLETION_PORTS_BASELINE` 指向本地 JSON。该配置包含 `sha256`、
整数 `entity` 和 `method`，以及两个非空指令位置数组 `outer` 和 `inner`。
