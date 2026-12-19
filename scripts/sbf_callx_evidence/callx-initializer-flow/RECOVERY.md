# 复现与证据恢复

本轮证据目录 `$SBF_CALLX_EVIDENCE/callx-initializer-flow`。受检版本 `1652ec1970fba24357e67e20098907c65ac02ab1`，树 `6905e0c5d0175543c13b4e06d6f1010e54c37ba7`。仓库仅提交通用回放逻辑、测试与使用文档；冻结 ELF、轨迹、凭据和原始输出仅存本地。项目原工作目录未切分支。参考上轮 `../callx-origin-chains/RECOVERY.md`。本轮脚本使用 Python 3.11、已有 z3-solver 和既有三轮只读验证索引。

## 不重新构建的检查

在原证据目录中只做摘要、索引和单成员校验。sha256 记录在 final/confirmed.json、*.index.json 及 cleanup-plan.json。归档按内容去重，每个成员名是解压后的 SHA-256。恢复不执行历史命令。恢复所有冻结输入约需 1.93 GB；不需要时不恢复。

~~~sh
D='$SBF_CALLX_EVIDENCE/callx-initializer-flow'
Q='$SBF_CALLX_NEVERD'
cd "$D"
python3 -B retain.py check raw search receipts scripts
dst=$(mktemp -d)
python3 -B retain.py restore raw "$dst" run-candidate/default/aldrin-v1/output.callx-entry-closure.json
python3 -B retain.py restore search "$dst" continue/aldrin-v1.json
cd "$Q"
python3 -B scripts/summarize_sbf_corpus.py --callx-contracts \
  --before "$D/run-candidate/default/report.json" --after "$D/run-candidate/conditional/report.json" \
  --output "$dst/comparison.md"
cmp "$dst/comparison.md" "$D/run-candidate/coverage.md"
~~~

- raw：本轮所有成功的原生输出；search：搜索、分支复算、临时轨迹核验和诊断；receipts：保留的逐程序确认、结果、错误和补丁；scripts：复核器和局部调度。删除仅限通过逐项校验且有恢复清单的中间文件。原始输入恢复依据 ../callx-matched-state/verified-inputs.json、sources.json 中的记录与相邻历史归档。
- 完整离线复验使用**独立副本**：在同一父目录下为本轮建新目录，恢复 scripts、receipts 和 search 到新目录，不覆盖现有版本。运行副本的 frozen.py 复原并逐份核对镜像和轨迹。在受检提交和工具 SHA-256 一致时使用未占用的标签运行 pinned_batch.py、certification.py；不要重复使用原有 run-candidate 或 final 输出目录。certification.py inputs 检查三轮旧路径与对照的来源。joint.py 复验四轮并集。CLI 合成夹具由 cli_fixture.py 在临时目录创建并删除。运行脚本前检查工具与路径；不要执行清理脚本来复核。
- 各阶段：continuations.py、initializers.py、schedules.py、frontier.py 只提出候选，equality.py 在原始指令上核对数值与控制流，certification.py 用 worker 重放与撤除对照；搜索状态不会输入 worker。独立约束只用来排除矛盾，不认定任何调用真实可达。scope.json 给出最终采用的核验索引。final/confirmed.jsonl 中旧的 coverage_routes 按 prior_route_base 解析，新证据相对本目录。原始输入与旧报告保持不变。
- 诊断：独立旧版性能采样超时并停止，不计入 288 项正式请求。第四轮初次运行在打印空搜索桶的计数时中止，修正统计后按文件继续，四轮每轮均核验了 66 个程序中的 3,144 个键。首次脚本同名导入问题已更名修复。前轮一条离线约束因 5 秒超时中断；past_isolated.py 在独立进程使用同样的判定器和时限，重新得到相同数值并重放了正反例。保留首轮记录，请勿将此离线复验与原预算批次混计。诊断日志保留。

## 重新构建与全量跑法

在独立干净的构建目录执行，要求源码和依赖已核对。编译入口会刷新 NeverSight 的依赖。原冻结资产缓存路径指向项目原工作目录；最终 worker 摘要 `d3a70f91eb9f3dd4104910239e001a35bdd68e255371a0285bd0b39d219f052f`。每个样本仅在原预算内计数，不能为超时样本代填。以下为可重跑命令，须先配置 Release 和 BUILD_TESTING。

~~~sh
CACHE=$SBF_CORPUS_ASSETS
OUT=$(mktemp -d)
python3 -B scripts/build.py build-callx --target neverd-sbf-corpus NeverDSBFAnalyzerTests NeverDSBFProgramImageTests NeverDSBFISAConformanceTests NeverDSBFSemanticTests NeverDSBFSolanaModelTests --parallel 8
NEVERD_RUN_SBF_PROTOCOL_CEILING_SCALE=1 ctest --test-dir build-callx -C Release -L '^(NeverDSBFAnalyzerTests|NeverDSBFProgramImageTests|NeverDSBFISAConformanceTests|NeverDSBFSemanticTests|NeverDSBFSolanaModelTests)$' -j 4 --output-on-failure
python3 -B -m unittest scripts.tests.test_sbf_corpus scripts.tests.test_sbf_artifacts scripts.tests.test_sbf_artifact_producers
python3 -B scripts/check_docs_i18n.py
git diff --check HEAD^ HEAD
# Use separate outputs and add the three flags only to the conditional invocation.
run_mode() {
  mode="$1"; shift
  python3 -B scripts/run_sbf_corpus.py --cache "$CACHE" --worker build-callx/bin/neverd-sbf-corpus --output "$OUT/$mode" --kinds callx-entry-closure callx-contexts --timeout 60 --memory-bytes 8589934592 --jobs 2 --scratch-flow-bytes 8388608 --retain-sources "$@"
}
run_mode default
run_mode conditional --assume-valid-contiguous-input --assume-zero-heap-word --assume-never-returning-syscalls
python3 -B scripts/summarize_sbf_corpus.py --callx-contracts --before "$OUT/default/report.json" --after "$OUT/conditional/report.json" --output "$OUT/comparison.md"
~~~

## 回退

在干净检出上先使用 `git apply --check "$D/rollback.patch"` 复核逆向差异。原件在 original/，修订件在 corrected/。正向统一差异 candidate.patch、反向差异 rollback.patch。 如需回退该合并，使用 `git revert -m 1 4b9c85dd2a00b6476eec3f4e7457ab18c2c4bbca`，不要再叠加逆向补丁。

## 清理后快速核对

保留本轮构建时，可在本轮证据目录中以只读方式核验账本、请求、证据文件、历史对照和清理计划摘要，无须解压 ELF 或重跑批次。合并树与受检树相同。历史对照从归档流中按哈希读取，禁止在清理后的目录直接重建或覆盖原始报告。

~~~sh
cd "$D"
python3 -B - <<'CHECK'
from assertions import *
assert inspect() == rd(d/'qualification.json')
chk=rd(d/'final-verification.json')
assert chk['tree'] == rev(chk['commit']+'^{tree}')
assert chk['cleanup'] == digest(d/'cleanup.json')
assert rd(d/'cleanup.json')['plan_sha256'] == digest(d/'cleanup-plan.json')
for label, path in [('report', d/'REPORT.md'), ('recovery', d/'RECOVERY.md'), ('summary', out/'confirmed.json'), ('proofs', out/'proofs.csv'), ('open', out/'remaining.csv')]:
    assert digest(path)==chk[label]
print(chk['commit'],chk['added'],chk['remaining'])
CHECK
~~~
