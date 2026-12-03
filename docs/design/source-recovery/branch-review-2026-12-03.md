# 65 个本地分支的合入核查

## 已执行的最终决定

按后续指令，本地和 origin 均只保留 `feat/abc-foundation`。下文是删除前的评审，
其中保留导入证明分支的建议已撤销。78 个其他本地分支及远端旧 `main` 已删除。
原先绑定的四个附加工作树改为停留在原提交，工作树文件不变。导入证明仅作为证据保存。
删除前的全部引用和完整提交号在 `~/.local/share/abcd/archives/branches-30c6b5eee.tsv`。
除下文已验证的 65 个归档分支外，其余 13 个本地分支和远端旧分支均可从主线历史恢复。

## 删除前的评审

核对主线 `feat/abc-foundation` 的 `d5178aa24`，远端同名分支一致。这里只列
头提交不在主线祖先链上的本地分支。

## 结论

**64 个分支不保留，1 个保留。** 这是当时的建议，以上方最终决定为准。

- 62 个 `codex/*` 分支全部不保留，无须再次合并。21 个含独有文档原文的分支也不保留。
  `codex/f1102-toast-reference` 和绑定的 `sendable-storage-review/abcd` 工作树均不再需要。
  代码已归入 `afb4f1fb3`。该工作树仍是当前会话的默认目录，移除前须切换会话目录。
- 旧主仓备份和 Community 测试实验两个分支均不保留。
- 唯一保留 `claude/imported-binding` 和绑定的只读证据工作树。保留供复核严格导入证明，
  不在此分支继续开发。所有后续开发在主线进行。

已生成本地增量归档 `~/.local/share/abcd/archives/divergent-65-d838c1174.bundle`，
依赖主线 `d838c1174` 的历史。已在只取主线历史的临时裸仓库中执行 bundle verify、
恢复所有分支、逐个核对 65 个分支名和完整提交号，并通过 Git 连通性检查。
归档 SHA-256 为 `499f79c0fac19edabcf77bc120d94809e80afb5c9239f253f2609553ad264fb5`。
归档不含未跟踪文件或 stash，未上传到远端。

其余三个分支有独有内容，均不宜直接合并。

- **保留评审材料** `claude/imported-binding`。9 个提交含独有证明和夹具，绑定只读证据工作树。
  主线评审 `40ab12cd2` 暂缓该方案。导出入口正常返回不能排除随后写回 Hole，
  且原生初始化可能重入。主线 `a27cd5af8` 的近似恢复没有提供等价的严格证明。
- **归档历史文档** `backup/main-checkout-pre-overwrite-20261012`。8 个提交仅改
  status.md，含 Harmony 配对语料构建、哈希及验证记录。无生产代码需合入。
- **归档实验** `wip/community-reset-experiment`。唯一提交只改测试替身，
  让 cell.reset 在值改变时通知观察者。主线仍直接赋值。缺少运行时依据，不宜改变测试预期。

## 方法与边界

逐分支枚举相对主线的全部提交，共 125 个不同提交。20 个与主线的完整稳定 patch-id
相同。排除文档后有 36 个代码补丁与主线稳定 patch-id 相同（含上述 20 个）。
其余提交不能单凭哈希判断。按共同祖先计算每个分支的净改动，定位主线对应提交，
比较文件路径、增删方向、行内容及重复次数，二进制按 Git 对象核对。
59 个 codex 分支的代码和测试净增删均能在对应提交中找到。另三个逐项审查如下。

- `f1080-class-key-diagnostics` 的测试在主线改读实际诊断字段 `source_failure.causes`。
- `f1096-launcher-selection-bd5` 的测试仍注册，主线保留 VM 模块参数，省略抑制实验警告的参数。
- `f1096-stage-prototype` 的主线实现显式标记独立阶段，按需索引异常快照，
  对不同快照跳过合并。保留主线的阶段前提，不能用旧原型覆盖。

这是提交与实现对照，没有逐分支重新运行全部测试。匹配历史改动不能证明后来所有重构
都保持等价。表中“文档”是分支净新增、在当前 docs Markdown 中未逐行找到的非空行数，
含改写和旧测量，不代表缺失功能。提交按新到旧列出，跨分支共享的提交会重复出现。
仅文档提交不单列主线映射。

| 本地分支 | 主线外提交（首个为分支头） | 主线对应提交 | 文档 | 原建议 |
|---|---|---|---:|---|
| `backup/main-checkout-pre-overwrite-20261012` | `e9e176fae` `c6a91972c` `bce1a07d0` `547f8890a` `f638aeba3` `8d8c0aac4` `49613e480` `21e320e87` | 无 | 81 | 不保留 |
| `claude/imported-binding` | `c5dc99e19` `6eaf1dc4a` `b1c01ad67` `71615c6df` `7c5958ada` `87330f2cc` `cb381612a` `728b3aa9d` `2f51d61dd` | 无 | 298 | 保留 |
| `codex/entry-ability-timing` | `846fffd3e` | `987bdccf9` | 0 | 不保留 |
| `codex/external-after-f1081` | `1c5b7a317` | `e416e6174` | 0 | 不保留 |
| `codex/external-dynamic-f1049` | `b40d831a3` | `eee68971f` | 0 | 不保留 |
| `codex/f1057-close-boundary-draft` | `1872bc078` | `db3ed66e6` | 5 | 不保留 |
| `codex/f1060-private-entry-draft` | `ecdb911d1` `9bde0dddf` | `fc5e901c3` | 4 | 不保留 |
| `codex/f1060-private-entry-production` | `9bde0dddf` | `fc5e901c3` | 0 | 不保留 |
| `codex/f1062-computed-literal-draft` | `497ecff67` `fc8384630` | `d2c4ad36a` | 0 | 不保留 |
| `codex/f1062-computed-literal-production` | `fc8384630` | `d2c4ad36a` | 0 | 不保留 |
| `codex/f1066-retained-array-draft` | `86be939cc` `5673cfcf9` | `4d77c2286` | 0 | 不保留 |
| `codex/f1066-retained-array-pre-slider` | `c4d2753c0` | `4d77c2286` | 0 | 不保留 |
| `codex/f1066-retained-array-production` | `5673cfcf9` | `4d77c2286` | 0 | 不保留 |
| `codex/f1068-array-pattern-draft` | `0d987cb01` `d6dffe09a` | `aa1586016` | 0 | 不保留 |
| `codex/f1068-array-pattern-production` | `d6dffe09a` | `aa1586016` | 0 | 不保留 |
| `codex/f1068-caller-cleanup-before-rebase` | `55e7d27c1` `99d64f17f` | `bd626e417` `2a43a9b63` | 3 | 不保留 |
| `codex/f1068-caller-cleanup-production` | `99d64f17f` | `2a43a9b63` | 0 | 不保留 |
| `codex/f1068-enumeration-before-rebase` | `01cc7022d` `3783a2b59` | `fce8bc804` `2e5c8b316` | 1 | 不保留 |
| `codex/f1068-enumeration-production` | `3783a2b59` | `2e5c8b316` | 0 | 不保留 |
| `codex/f1068-pattern-loop-draft` | `475e538dd` `0733c18c3` | `f57641249` | 0 | 不保留 |
| `codex/f1071-reference-prefix-draft` | `cd37b5718` `d4c098df7` | `c18df7449` | 57 | 不保留 |
| `codex/f1075-computed-review` | `ed3c69b37` `8729467a4` `9b9cea7b1` `ac5430568` | `09829095c` | 61 | 不保留 |
| `codex/f1075-snapshot-review` | `adcf54eb6` `7ed1cdec8` `7f50b3456` | `4abcf05c9` | 33 | 不保留 |
| `codex/f1075-spread-review` | `41f5ecbfd` `6dc796b1f` `961f777a8` | `9d0c12a6a` | 2 | 不保留 |
| `codex/f1076-renewal-demand` | `e8148442d` `3598f425c` `fde0a0bdd` `0d55426e2` | `9ff1c15cc` | 0 | 不保留 |
| `codex/f1079-buffered-method-name` | `25a5216fb` `fab2c56fd` | `a8011f304` | 0 | 不保留 |
| `codex/f1079-phased-cell-postfix` | `e762baeac` `9df013404` `9fa87e596` | `6a3f6f9ca` | 0 | 不保留 |
| `codex/f1079-phased-cell-postfix-with-status` | `7ad173c05` `9df013404` `9fa87e596` | `6a3f6f9ca` | 24 | 不保留 |
| `codex/f1080-checked-nested-reference` | `70bd93713` `d8c2fb1c7` `d23746fd2` | `f911417e3` | 0 | 不保留 |
| `codex/f1080-class-key-diagnostics` | `9d8e1434b` | `f1e6c2932` | 0 | 不保留 |
| `codex/f1081-staged-object` | `cb0c9a9a6` `a35427cc0` `ffc968a42` `df408c50a` `566ffe403` | `614afb85d` | 0 | 不保留 |
| `codex/f1081-try-selection` | `3d2fe0fd3` `24d3a7229` `a6546e722` `6f96e4206` `dc5f79202` `0943ac10b` `b4751678c` `8b11881d2` | `964b68f52` | 0 | 不保留 |
| `codex/f1096-launcher-selection-bd5` | `5bb053f27` `610a0fa69` | `21a7039f5` | 2 | 不保留 |
| `codex/f1096-stage-prototype` | `b422da5c4` `6bf858551` | `8b4f143b9` | 11 | 不保留 |
| `codex/f1099-phased-order` | `62b8d5c84` `cb071f21c` | `f5fa796d3` | 1 | 不保留 |
| `codex/f1102-toast-reference` | `c3bcd1a43` `91426c55f` `5991d9b9f` | `afb4f1fb3` | 0 | 不保留 |
| `codex/for-of-performance-pilot` | `bd0345791` `479b21fb8` `07ed5ca41` | `ef2cc02dd` `408934240` `cc0632b94` | 0 | 不保留 |
| `codex/ordered-ability-stage` | `6ea1776aa` | `6d569ccb0` | 0 | 不保留 |
| `codex/ordered-after-config` | `c2d826109` | `4ca2bf46f` | 0 | 不保留 |
| `codex/ordered-entry-ability` | `d13b0bcf4` `c197fbe82` | `696d9c8e1` `c67703a52` | 2 | 不保留 |
| `codex/ordered-migrate-literal` | `c4d0fffb8` `32459c7cf` `6ea1776aa` | `b1e4f5463` `b98659869` `6d569ccb0` | 9 | 不保留 |
| `codex/record-131-hybrid-renderer` | `ace6f94f6` | `180c18199` | 0 | 不保留 |
| `codex/record-134-renderers-manager` | `e6888a9aa` | `b379bd9b6` | 0 | 不保留 |
| `codex/record-141-property-factory` | `1ed659b91` `378943bfd` | `180c18199` `9b48efbc3` | 3 | 不保留 |
| `codex/record-187-resource-handling` | `795f92ff3` | `17fd4c64b` | 0 | 不保留 |
| `codex/record-212-card-sdk-renewal` | `bf3f761c4` `6ef307c9a` | `f9ad3599e` `a6e3b22cf` | 1 | 不保留 |
| `codex/record-212-carried-family` | `381ed72b4` | `eda162163` | 0 | 不保留 |
| `codex/record-212-carried-lifetimes` | `7f4562f64` | `50e9d8613` | 0 | 不保留 |
| `codex/record-212-carried-recovery-flow` | `a2c0857db` | `d33667eae` | 0 | 不保留 |
| `codex/record-212-carry-placement` | `2c44fdf49` | `531681243` | 13 | 不保留 |
| `codex/record-212-carry-topology` | `8e2a5daaf` `c31f746f2` | `091bdaa69` `3dca5c84d` | 0 | 不保留 |
| `codex/record-212-carry-transport` | `6d58ee2a4` | `fee3b2e6f` | 0 | 不保留 |
| `codex/record-212-file-carry` | `88f6b0066` | `d33667eae` | 0 | 不保留 |
| `codex/record-212-restore-frontiers` | `e8709b87f` | `600ea4630` | 0 | 不保留 |
| `codex/record-212-slot-activations` | `5b621a255` `bf3f761c4` `6ef307c9a` | `6d5323a59` `f9ad3599e` `a6e3b22cf` | 1 | 不保留 |
| `codex/repo-samples-compact-paths-7d9` | `7d998d348` `75f204131` `2a339d92d` `4fec18cd8` | `5c2f3b4e4` | 39 | 不保留 |
| `codex/repo-samples-exception-lifetime-9991` | `9991f3b6c` | `2dfd53639` | 1 | 不保留 |
| `codex/repo-samples-predicate-owner-b64` | `b64d97d47` `c2bc7419f` | `edc5cc917` | 36 | 不保留 |
| `codex/shared-continuation-suspension` | `7386e9d6f` | `58612c2c7` | 0 | 不保留 |
| `codex/shared-tagged-loop-exits` | `290b41f7b` | `1a4af178d` | 0 | 不保留 |
| `codex/source-carry-child-expressions` | `dfa43a953` | `091bdaa69` | 0 | 不保留 |
| `codex/source-carry-child-proof` | `8e8f6c47c` | `d33667eae` | 0 | 不保留 |
| `codex/source-carry-guard-expression` | `2260d9b11` `f51f67cec` | `4cb278847` `af2b35ecd` | 0 | 不保留 |
| `codex/source-carry-state` | `5ae3d5781` | `fd91065bb` | 0 | 不保留 |
| `wip/community-reset-experiment` | `1565478f8` | 无 | 0 | 不保留 |
