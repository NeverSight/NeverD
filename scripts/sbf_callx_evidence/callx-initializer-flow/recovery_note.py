from assertions import *
s=rd(out/'confirmed.json');i=s['identity']
pr=rd(d/'merge.json') if (d/'merge.json').exists() else None
text=f"""# 复现与证据恢复

本轮证据目录 `{d}`。受检版本 `{i['head']}`，树 `{i['tree']}`。仓库仅提交通用回放逻辑、测试与使用文档；冻结 ELF、轨迹、凭据和原始输出仅存本地。项目原工作目录未切分支。参考上轮 `../callx-origin-chains/RECOVERY.md`。本轮脚本使用 Python 3.11、已有 z3-solver 和既有三轮只读验证索引。

## 不重新构建的检查

在原证据目录中只做摘要、索引和单成员校验。sha256 记录在 final/confirmed.json、*.index.json 及 cleanup-plan.json。归档按内容去重，每个成员名是解压后的 SHA-256。恢复不执行历史命令。恢复所有冻结输入约需 1.93 GB；不需要时不恢复。

~~~sh
D='{d}'
Q='{q}'
cd "$D"
python3 -B retain.py check raw search receipts scripts
dst=$(mktemp -d)
python3 -B retain.py restore raw "$dst" run-candidate/default/aldrin-v1/output.callx-entry-closure.json
python3 -B retain.py restore search "$dst" continue/aldrin-v1.json
cd "$Q"
python3 -B scripts/summarize_sbf_corpus.py --callx-contracts \\
  --before "$D/run-candidate/default/report.json" --after "$D/run-candidate/conditional/report.json" \\
  --output "$dst/comparison.md"
cmp "$dst/comparison.md" "$D/run-candidate/coverage.md"
~~~

- raw：本轮所有成功的原生输出；search：搜索、分支复算、临时轨迹核验和诊断；receipts：保留的逐程序确认、结果、错误和补丁；scripts：复核器和局部调度。删除仅限通过逐项校验且有恢复清单的中间文件。原始输入恢复依据 ../callx-matched-state/verified-inputs.json、sources.json 中的记录与相邻历史归档。
- 完整离线复验使用**独立副本**：在同一父目录下为本轮建新目录，恢复 scripts、receipts 和 search 到新目录，不覆盖现有版本。运行副本的 frozen.py 复原并逐份核对镜像和轨迹。在受检提交和工具 SHA-256 一致时使用未占用的标签运行 pinned_batch.py、certification.py；不要重复使用原有 run-candidate 或 final 输出目录。certification.py inputs 检查三轮旧路径与对照的来源。joint.py 复验四轮并集。CLI 合成夹具由 cli_fixture.py 在临时目录创建并删除。运行脚本前检查工具与路径；不要执行清理脚本来复核。
- 各阶段：continuations.py、initializers.py、schedules.py、frontier.py 只提出候选，equality.py 在原始指令上核对数值与控制流，certification.py 用 worker 重放与撤除对照；搜索状态不会输入 worker。独立约束只用来排除矛盾，不认定任何调用真实可达。scope.json 给出最终采用的核验索引。final/confirmed.jsonl 中旧的 coverage_routes 按 prior_route_base 解析，新证据相对本目录。原始输入与旧报告保持不变。
- 诊断：独立旧版性能采样超时并停止，不计入 288 项正式请求。第四轮初次运行在打印空搜索桶的计数时中止，修正统计后按文件继续，四轮每轮均核验了 66 个程序中的 3,144 个键。首次脚本同名导入问题已更名修复。前轮一条离线约束因 5 秒超时中断；past_isolated.py 在独立进程使用同样的判定器和时限，重新得到相同数值并重放了正反例。保留首轮记录，请勿将此离线复验与原预算批次混计。诊断日志保留。

## 重新构建与全量跑法

在独立干净的构建目录执行，要求源码和依赖已核对。编译入口会刷新 NeverSight 的依赖。原冻结资产缓存路径指向项目原工作目录；最终 worker 摘要 `{i['worker_sha256']}`。每个样本仅在原预算内计数，不能为超时样本代填。以下为可重跑命令，须先配置 Release 和 BUILD_TESTING。

~~~sh
CACHE=$SBF_CORPUS_ASSETS
OUT=$(mktemp -d)
{(d/'pr.md').read_text().split('~~~sh')[1].split('~~~')[0].strip()}
~~~

## 回退

在干净检出上先使用 `git apply --check "$D/rollback.patch"` 复核逆向差异。原件在 original/，修订件在 corrected/。正向统一差异 candidate.patch、反向差异 rollback.patch。"""
if pr:
    text+=f" 如需回退该合并，使用 `git revert -m 1 {pr['mergeCommit']['oid']}`，不要再叠加逆向补丁。"
(d/'RECOVERY.md').write_text(text+'\n')
