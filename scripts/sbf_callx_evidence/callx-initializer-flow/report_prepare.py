from assertions import *
s=rd(out/'confirmed.json');a=inspect()
i=s['identity'];stats=s['stats'];proofs=s['static_proofs']
rawfail=raw(out/'nonpass.csv')
r=rd(run/'audit.json')
def ratio(x,base=7574):return f'{x:,}/{base:,}（{100*x/base:.2f}%）'
def timeout_rows():
    for t in r['failed']:
        yield f"- {t['sample']} · {t['mode']} · {t['kind']} · {t['status']} {t['seconds']:.3f} 秒，[原始回执](run-candidate/{t['receipt']})"
def summary_rows():
    for title,m in [('默认','default'),('条件','conditional')]:
        b=stats[m]
        yield f"| {title} | {b['callx-contexts:passed']}/72 | {b['with_target']:,}/{b['measured_sites']:,} | {ratio(b['with_target'])} | {b['callx-entry-closure:passed']}/72 | {b['closed']} | {b['excluded']} |"
reg=s['prior_verified'];prior_count=sum(d['paths'] for d in reg.values());controls=sum(d['controls'] for d in reg.values())
sc=s['search'];gap=s['by_needed_proof']
proposal_count=sum(len(rd(f)['candidates']) for group in sc['groups'] for f in (d/group).glob('*.json'))
name={'bind receiver or operand origin':'缺少接收对象或操作数来源','prove earlier callback + same receiver':'前序回调与接收对象未能同时证明','prove intervening effects preserve the word':'缺少跨写入或调用的字节保持证明','prove local heap descriptor from a real caller':'缺少真实调用方的堆描述符构造证明'}
prefix=f"""# Solana DEX · CALLX 路径和全清单复验

以 #3020 的 3,144 处未决项为起点，本轮新确认 **{s['new_count']} 处有条件的静态路径**。原始 4,515 处累计确认 {4515-s['still_open']:,} 处，仍有 **{s['still_open']:,} 处**。7,574 处中有目标或入口排除证据的去重合计为 {ratio(a['evidenced'])}。这不是所有输入上的闭合率，也不是交易实测覆盖率。

[全清单](final/all-sites.csv) · [原始 4,515 处](final/all-4515.csv) · [新增](final/new.csv) · [逐条证明](final/proofs.csv) · [未决](final/remaining.csv) · [各程序](final/programs.csv) · [完整账本](final/confirmed.jsonl) · [统计](final/confirmed.json)

## 最终版批次

| 模式 | 上下文完成 | 有目标 / 已测 | 有目标 / 全清单 | 入口查询完成 | 闭合程序 | 入口排除 |
|---|---:|---:|---:|---:|---:|---:|
{chr(10).join(summary_rows())}

两组上下文相交 {s['overlap']:,} 处，分子包括单值和有限目标集，不相加。条件上下文使用有效连续输入、初始堆首字为零、宿主遵守不返回约定。条件入口查询只使用宿主不返回约定。每个程序执行两种模式、每种模式两项独立请求。并发 2，每请求 60 秒、进程组采样 RSS 8 GiB、输入 64 MiB、输出 512 MiB、scratch 流 8 MiB。{a['passed']}/288 成功；与上轮共同成功的 {s['common_identical']} 份输出逐字节相同。失败不补旧值、不删分母，也不视为不可达。
{chr(10).join(timeout_rows()) or '- 本轮无超时或其他失败。'}

[288 项请求](run-candidate/all-requests.json) · [汇总](run-candidate/coverage.md) · [本轮失败](run-candidate/coverage.failures.csv) · [历次失败，共 {len(rawfail)} 条](final/nonpass.csv) · [审计](run-candidate/audit.json)

## 证据边界

- 两种独立入口查询中，闭合结果排除的是同一批 {stats['default']['excluded']} 处。另有 [Quantum 复验](candidate-observed/quantum-replay/replay.json) 在镜像不变、宿主遵守约定且 abort 不返回的条件下排除 21 处，共 {a['entry']} 处，本轮新增 0。另有 5 处入口目标上界。入口未闭合的程序不会因为没在清单中出现就被判不可达。MedIR 排除与入口排除不相加。
- 复验 1,572 份既有离线记录，去重后 981 份、16,922,366 步、71 个程序。实测 1,073 处、1,592 个位点/目标对，新增 0。未提交交易，未采集新链上数据。
- 四轮按冻结程序哈希与槽号核对 {sc['checked']:,} 处，产生 {proposal_count:,} 条候选路径，涉及 {sc['suggested']} 处。{sc['scalar_matched']} 处通过独立初筛，{s['new_count']} 处通过全部条件；其余候选和未取得路径的项目仍未决。复查旧版 {prior_count:,} 条路径及 {controls:,} 个对照。
- 新证据分布在 {proofs['programs']} 个程序，累计 {proofs['steps']:,} 步。先按原始指令独立计算并检查分支约束，再以 Release worker 核对同一序列和具体目标；不注入寄存器、内存、上游回调或目标。{proofs['normal_returns']} 条依赖中间调用正常返回。删去来源后，{proofs['controls'].get('0',0)} 条不能得出原目标，{proofs['controls'].get('1',0)} 条更早的调用边未能证明。两轮复验文件的摘要逐一相同。分支约束可满足并不证明整笔交易可达。
- 新增的是路径搜索的结果，不计入默认覆盖、条件覆盖或实测。使用旧工具时第一轮已有 {a['previous_worker_first_stage']} 处通过对照。按独立验证器对比，本轮新证据中有 {proofs['equality']} 处需要新增的等值推理；不把其余发现归功于代码修复。没有转入单个 DEX 专项。

[入口状态](final/entry-status.csv) · [入口排除](final/entry-unreachable.csv) · [目标上界](final/entry-bounds.csv) · [实测](final/observed.csv) · [复核前轮](candidate-previous/index.json) · [未接受的候选](final/rejected.csv)

## 未决的证明条件

{chr(10).join('- '+name[k]+f'：{n:,} 处。' for k,n in gap.items())}

[接收对象](final/remaining-origins.csv) · [操作数](final/remaining-operands.csv) · [入口状态](final/remaining-frontiers.csv)

## 通用修复与验证

单帧路径和跨调用路径可从 64 位 JEQ 跳转或 JNE 直落的明确相等边获得常量。只有比较结果对应不同后继时才成立。不会用 32 位相等补高位，也不跨未验证的调用保留被破坏的寄存器。没有修改上下文分析和入口闭合的默认行为。[10 个 CLI 合成用例](cli-validation.json)在最终版 worker 上通过，合成输入未计入冻结清单。对旧版本 Lifinity 条件超时另做过采样诊断，未取得可纳入覆盖的输出，正式结果只来自原预算批次。

[修复前](red.log) 两项失败，[修复后](green.log) 两项通过。[Release](candidate-ctest.log) 477 项、[Python](candidate-python.log) 43 项及[文档检查](candidate-docs.log)通过。一条旧路径初次独立求解超时，保持相同公式和 5 秒限制，[隔离复跑](past-isolated.log) 4.493 秒得到原结果；原生正例和撤除对照重新执行。[首次记录](candidate-past.log) · [超时诊断](prior-diagnostic.log) · [隔离验证记录](independent-recheck.json)。

[补丁](candidate.patch) · [回退](rollback.patch) · [复现和恢复](RECOVERY.md) · [清理](cleanup.json)

- 受检提交：{i['head']}
- Git 树：{i['tree']}
- Worker SHA-256：{i['worker_sha256']}
- 冻结清单 SHA-256：{i['manifest_sha256']}
- 账本 SHA-256：{s['ledger_sha256']}
"""
if (d/'merge.json').exists():
    pr=rd(d/'merge.json')
    prefix+=f"\n[PR #{pr['number']}]({pr['url']}) 已合并至 dev，提交 {pr['mergeCommit']['oid']}。\n"
(d/'REPORT.md').write_text(prefix)
