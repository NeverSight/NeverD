# 复现与证据恢复

本轮证据目录 `callx-memory-paths`（同级的 `callx-synthetic-exec` 存放合成执行）。最终 worker SHA-256 `cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161`，由合并提交 `68175cb7988d416f9d7b49dd940a48cfff8cd1fc` 构建（父提交为 dev `542c6535b5` 与 PR #3041 头 `8b19569437`；重定位代码地址闭包及审阅修复）。PR 头构建的 worker 为 `84d6609c…`；dev 的新提交改变了链接进来的代码，所以合并后哈希不同，证书与批次输出不变。路线修复所用 worker `f2260a389b7c107faa80260f359050b25bf831326397ff005f5efbb94c9eb395` 对应合并提交 `ffdc7a615c8bb2aae0ce2d159b8fa62fef295842`（树 `905691ac52d3`），其批次是 `run-route`。#3033 worker `d3a70f91…` 的副本是 `baseline-worker`。仓库只提交通用代码、测试与文档；冻结 ELF、轨迹、输入夹具和原始输出只存本地。上一轮见 `../callx-initializer-flow/RECOVERY.md`。脚本使用 Python 3.11 与 z3-solver 4.13。

## 路线证明

```sh
E=$SBF_CALLX_EVIDENCE/callx-memory-paths
cd "$E"
# 第二轮引导搜索（扩大预算；排除已认证位点），再独立筛查
CERTIFIED=memory,cells NEVERD_RECEIVER_WORKER=$E/route-worker python3 -Bu guided2.py
NEVERD_RECEIVER_WORKER=$E/route-worker python3 -B checking.py guided2-ok guided2
# guided3 同理（guided3.py，CERTIFIED=memory,cells,route），筛查与只认证新组见 after-guided3.sh（标签 route3）
# 用最终 worker 认证四组候选：完整路线 + 撤除对照，正向与复跑两轮须一致
EXTRA_GROUPS=guided2 NEVERD_RECEIVER_WORKER=$E/route-worker \
  EXPECTED_WORKER_SHA256=f2260a389b7c107faa80260f359050b25bf831326397ff005f5efbb94c9eb395 \
  python3 -B certify_memory.py <新标签>
```

以物化点为根的搜索（需先有 `relocated/out7` 与当前 `final/`；认证用合并后的 worker 副本 `final-worker`，SHA-256 `cdc297fe…`）：

```sh
JOBS=4 python3 -B guided4.py && sh after-guided4.sh   # 规整候选文件、独立筛查、认证为 route4
JOBS=4 python3 -B guided5.py && sh after-guided5.sh   # 加一层调用方、更大距离与预算，认证为 route5
python3 -I build_ledger.py --labels route route3 route4 route5 --runs "$X/verify-realized/ledger.jsonl" --relocated relocated/out7
```

- 不同标签使用独立输出目录（`<标签>-proofs/-positive/-repeat`），不要覆盖 `route-*`。`memory` 是同一候选集在 #3033 worker 上的认证，`cells` 是修复初版（每快照成员）worker 上的认证，二者用于区分搜索收益与修复收益。
- 候选、筛查与认证模块沿用 Codex 前几轮的 `entry.py`、`seek.py`、`checking.py`、`qualify_paths.py`，经 `NEVERD_RECEIVER_WORKER` 指定 worker。

## 合成执行

```sh
X=$E/../callx-synthetic-exec
(cd "$X/harness" && cargo build --release --offline)   # 证据重放：未改动的 LiteSVM 0.14.0
(cd "$X/explore2" && cargo build --release --offline)  # 搜索：附带只读 sol_memcmp_ 观测
python3 -I "$X/tools/batch.py" --root "$X" --assets $SBF_CORPUS_ASSETS \
  --round <轮次> --resume-round <上一轮> --seconds 600 --jobs 4 --exe explore2/target/release/sbf-explore2 \
  --open-only "$E/final/remaining.csv"
python3 -I "$X/tools/verify.py" --root "$X" --assets $SBF_CORPUS_ASSETS \
  --final "$E/../callx-initializer-flow/final" --rounds <轮次> --out "$X/verify-<轮次>"
```

完整账本（含路线 route…route7、各轮可实现执行、投影与重定位闭包；`--bounds` 给其余位点登记前提条件下的目标上界）：

```sh
cd "$E" && python3 -I build_ledger.py --labels route route3 route4 route5 route6 route7 \
  --runs "$X/verify-realized/ledger.jsonl" "$X/verify-realized-r5/ledger.jsonl" "$X/verify-realized-r6/ledger.jsonl" "$X/verify-realized-r7/ledger.jsonl" \
  --relocated relocated/out7 \
  --projected "$X/projection5/certified.json" "$X/projection6/certified.json" "$X/projection-r7/certified.json" --bounds
```

第五、六轮（可实现续跑与靠近开放位点的选种）及轨迹投影：

```sh
cd "$X"
(cd explore4 && cargo build --release --offline)
python3 -I tools/batch.py --root "$X" --assets "$A" --round r5 --resume-round r4 --seconds 300 --jobs 4 \
  --exe explore4/target/release/sbf-explore4 --open-only "$E/final/remaining.csv" --extra "--anchor-solve 300 --realize-resume 1"
sh after-r5.sh                                        # 复验、可实现重放
python3 -I tools/keep_pcs.py "$E" projection5/keep    # 开放位点附近的槽位图
python3 -I projection5/replay.py                      # 未改动的回放器重放语料，只留经过这些槽的轨迹
python3 -I projection5/run.py "$E" "$X" <程序...>      # 投影搜索（独立检查与最小化）
python3 -I projection5/certify.py "$E" "$X" <程序...>  # 合并后 worker：完整投影 + 全部撤除对照
cd "$E" && python3 -I build_ledger.py --labels route route3 route4 route5 \
  --runs "$X/verify-realized/ledger.jsonl" "$X/verify-realized-r5/ledger.jsonl" \
  --relocated relocated/out7 --projected "$X/projection5/certified.json"
```

第六轮同上，`--resume-round r5` 并加 `--keep-pcs $X/projection6/keep/{name}.bin`。

`verify.py` 对每个新位点取最早命中它的输入夹具，在 `harness`（无 syscall 覆盖）上重放，再用 `worker`（#3033）以 `--kind=callx-trace` 校验每条重放轨迹；只有 worker 报出同一位点/目标对才写入账本。单个夹具可直接重放：

```sh
"$X/harness/target/release/sbf-explore" --so <ELF> --program-id <ID> --out <空目录> --replay <fixture.json>
```

## 账本与批次

```sh
cd "$E"
# 先把合成证据改成可实现输入并重放复验（真实密钥对签名者、lamports 上限、无伪造可执行账户）
python3 -I "$X/tools/realize.py" --root "$X" --assets $SBF_CORPUS_ASSETS \
  --ledgers "$X/verify-r1/ledger.jsonl" "$X/verify-r2/ledger.jsonl" "$X/verify-r3/ledger.jsonl" --out "$X/verify-realized"
python3 -I build_ledger.py --labels route route3 --runs "$X/verify-realized/ledger.jsonl"   # 生成 final/
sh run-route.sh            # 按原预算重跑 72 个 SO；运行期间暂停合成执行进程
python3 -I compare_batch.py run-route   # 与 #3033 批次逐请求比对输出摘要
```

账本优先级：从入口执行到的证据优先于路线证明；重定位闭包只关闭仍无证据的位点，在已有作用域目标或无前提入口排除的位点上只作旁证。分母始终为 7,574，超时与失败不补值。

## 重定位代码地址闭包

```sh
cd "$E/relocated"
python3 -B run.py out7            # 72 个程序各跑一次 --kind=callx-relocated-closure，记录 runs.json
python3 -B certify.py out7        # 独立检查：在 agave 捕获的映像上重算代码字、vtable、NoReturn 与汇点并验证证书
python3 -B slots.py out7          # 由账本写出全部 CALLX 位点清单 callx-slots.json
python3 -B trace_check.py out7    # 全部覆盖位图与轨迹：执行槽须在 reachable_ranges 内，CALLX 目标须在 released_slots 内
python3 -B p2_check.py            # vtable 前提：轨迹中从 vtable 内读出目标的加载，其基址须在同一 vtable 内
python3 -B check.py out7          # 与账本交叉核对：被排除位点无观测或合成目标
cd "$E"
python3 -I build_ledger.py --labels route route3 --runs "$X/verify-realized/ledger.jsonl" --relocated relocated/out7
sh run-relocated.sh               # 最终 worker 按原预算重跑 72 个 SO，三种 CALLX 请求
python3 -I compare_relocated.py run-relocated relocated/out7   # 既有请求对照 #3033，新请求对照独立核验过的证书
```

`certify.py` 经 `entry.py` 读取 `images/` 下由 agave 加载器捕获的映像，不经 NeverD 加载器。`danger_proto.py`（把扣留条件放宽为"之后不再执行 CALLX/CPI/未解析调用"）和 `why_reachable.py`（未决位点的可达方式）只作估计。

按方法槽收窄与核对：

```sh
cd "$E/relocated"
python3 -B slot_bounds.py out7            # 函数内到达定义均为偏移 24/32/40 加载的位点：写 out7/slot-bounds.json
python3 -B slot_bounds_validate.py out7   # 同一规则用于有观测、合成或路线目标的位点：写 out7/slot-bounds-ground-truth.json
python3 -B check_slot_bounds.py           # 已知目标须全在上界内；不在则以非零退出（结果写 slot-bounds-ground-truth-check.json）
python3 -B census_open.py out7            # 未决位点的执行接近程度（census-open.json）
python3 -B frontier.py out7               # 未决位点的执行边界：分支、未返回调用、物化未派发（frontier.json）
python3 -B ipcp_vs.py out7                # 值集传播剪枝：被排除位点、决定它的分支与取值、执行槽全须可达（ipcp.json）
python3 -B ipcp.py out7 ipcp-constants.json   # 只用单个常量的旧版本，结果是上面的子集（对照）
python3 -B ipcp_vs.py out7 ipcp-vs-fixed.json # 修正"两边同一后继"细化后重跑，排除集合须与 ipcp.json 相同
sh run-ms.sh ms                               # 内存摘要版本（ipcp_ms.py）六路运行，写 ipcp-ms-shard*.json，合并为 ipcp-ms.json
VSP_STRICT=1 sh run-ms.sh strict              # 不用帧纪律前提 P3：未知偏移的帧指针写入按绝对栈写处理（对照）
python3 -B frame_check.py out7 <程序...>       # P3 的轨迹核对：帧派生指针的每次读写须落在该帧内（v3 不适用），写 frame-discipline.json
python3 -B guard_sources.py                   # 未决位点最近未执行分支的比较值来源（估计）
python3 -B bound_stats.py                     # 只有上界的位点：上界种类与大小、未决条件、可达方式
```

`ipcp_ms.py` 的三项自检都须为 0：执行过的槽须可达（`executed_not_reached`）、轨迹中每个相邻转移须是分析走过的边（`unreached_edge_count`）、轨迹每一行中分析认定为常量集合的寄存器须取集合中的值（`value_violations`）。

路线修复（route14，[repair.py](repair.py)）：对以往搜索留下被拒候选的仍未决位点，沿候选符号执行到第一个不可能的分支，再做带增量 z3 可行性检查的深度优先搜索；带回退的版本写入 guided16：

```sh
cd "$E"
sh launch-repair.sh                       # 三路运行 repair.py guided14（repair-names.txt 列出的程序）
sh after-guided14.sh                      # 修复前先清空 guided14-ok 与 route14-*：筛查会跳过已有输出的程序
sh launch-repair16.sh                     # 带回退的修复，写入 guided16
sh after-guided16.sh                      # 筛查并认证为 route16（先清空 guided16-ok 与 route16-*）
python3 -B repair.py --fresh guided15 <程序>   # 从物化点及其一、二层调用方起搜（实测无命中）
```

## 帧纪律前提下的路线（frame-discipline routes）

worker 新增的 `--assume-frame-discipline`（NeverD #3068，合并提交 `e3d00440d0c01ec4a4196a219103c2db01d3d466`；PR 头 worker `3ced9d55…` 的副本为 `fd-worker`，合并后 worker `ed6cc69582dfa08d262028f464fc0783f5abc53dda67656dac06b7be9cdae135` 的副本为 `merged-fd-worker`，账本采用后者的认证 `fdm1`、`fdm1b`）在“帧派生指针不出本帧”的前提下，让 `callx-route` 跨过不进入的调用和经未确定地址的写入时保留未暴露帧的事实。证据目录中的流程：

```sh
cd "$E"
sh -c 'for i in 0 1 2 3 4 5; do python3 -B oracle_probe.py escape-lane$i.json $(cat relocated/ms-shard$i.txt) & done; wait'
                                          # Escape 执行器的全新根搜索（oracle-*.json 是不保守的上界对照）
python3 -B fd_collect.py fd1 escape-lane*.json   # 复现路线；Escape 重放须给出同一目标，普通规则重放不得给出
python3 -B escape_repair.py guided17 <程序...>   # 以往被拒候选在同一执行器下的修复
python3 -B fd_collect.py --from-candidates guided17 fd2   # fd2all = fd2 加上 Python 对照误判为“普通规则即可”的候选
python3 -B certify_fd.py fd1 fd1 fd-worker <worker SHA-256>   # 原生：带前提给出目标、不带前提不给出、复跑逐字节相同
python3 -B certify_fd.py fd1 fdm1 merged-fd-worker ed6cc695…   # 账本采用合并后 worker 的认证：fdm1、fdm1b（fd1b = 原生普通规则不成立的“普通”候选）、fdm2
sh after-guided18.sh                                       # 原生普通规则即成立的 5 条走标准流程，记为 route18
python3 -B relocated/frame_check.py relocated/out7 <程序...>     # 前提的轨迹核对
sh run-fd.sh && python3 -B compare_batches.py run-fd run-relocated   # 合并后 worker 按原预算重跑 72 个 SO 并逐项比对
```

本轮另外三项只产生负结果的扫描与原型（结果文件保留）：`skeleton.py`（以轨迹为骨架、从格式化调用方起的深路线）、`$X/concolic/valsweep.py`（指令数据逐字节非法值）、`$X/concolic/acctsweep.py`（构造账户数据中被比较字节的边界值）。

## 以所在函数为根的搜索与格式规格分析（本轮）

```sh
cd "$E"
# 以位点所在函数（及其直接调用方）的物化点为根，只取闭包可达的根，按原生帧规则执行
for i in 0 1 2 3 4 5 6 7; do ESC_NATIVE_FRAMES=1 python3 -B owner_probe.py owner3-lane$i.json $(cat own3-lane$i.txt) & done; wait
sh own_batch.sh 7 guided25                 # 认证；本轮为 0 条（唯一的 aquifer 路线与前一轮被拒的相同）
HEAP_FRESH=1 ESC_NATIVE_FRAMES=1 python3 -B owner_probe.py ownerH-<程序>.json <程序>   # 堆游标为零的试验
python3 -B relocated/spec_branch.py        # 每个程序的 write 规格分支在轨迹中是否走过（out7/spec-branch.json）
python3 -B relocated/placeholder_scan.py <程序...>   # 静态定位 write 与只读数据中的规格表（栈上建表时不可靠）
python3 -B relocated/frame_escape_check.py relocated/out7 <程序...>   # 帧指针是否存入栈外（P3'）
python3 -B relocated/regdef_check.py relocated/out7 <程序...>         # 未定义寄存器的读取（前提 R）
python3 -B relocated/slot_reach_check.py relocated/out7 <程序...>     # 只在 vtable 中出现的方法是否只经本槽加载调用
python3 -B relocated/specdead.py <程序...>  # write 规格分支不可达的按需证明（out7/specdead/<程序>.json）
python3 -B relocated/argfn_check.py <程序...>   # 前提 A 的轨迹核对：参数回调只经 write 的参数循环调用（out7/argfn-check/）
python3 -B relocated/rangedead.py <程序...>  # 函数内区间分析的死边与排除，含逐行取值、边与槽核对（out7/rangedead/）
python3 -B relocated/fmttype.py              # 按函数形状记录轨迹认定的 Formatter 参数（FT_OUT 指定 out7/fmt-typed-shapes-lane*.json）
python3 -B relocated/fmtguard.py <程序...>  # Formatter 选项判定与排除（out7/fmtguard/）；先对全部程序跑一遍，
                                            # 让各程序的 fmt-ptr-loads-<程序>.json 齐全，再对证明成立的程序重跑
sh rebuild-ledger.sh                         # --range-dead relocated/out7/rangedead --fmt-guard relocated/out7/fmtguard
```

顺序：`specdead.py` → `argfn_check.py` → `rangedead.py` → `fmtguard.py`（读 specdead 结果与 rangedead 的死边）→ `vtflow_check.py` 与 `vtflow_targets.py` → 重建账本。

`relocated/vtflow_targets.py <程序...>` 给只有上界的位点求 vtable 来源目标集合（out7/vtflow-targets/；账本 `--vtflow`，唯一目标入 `vtable_flow_target`，经空值判断而无目标的入 `vtable_flow_unreachable`）。`relocated/vtflow_check.py <程序...>` 在轨迹上核对 specdead 的 vtable 来源求解（含按分配点命名的堆对象，前提 H）：解析出的派发调用，执行到的目标必须在预测内（out7/vtflow-check/）。`relocated/argreg_check.py <程序...>` 静态核对“调用前只供该调用使用的寄存器就是参数”（结果 out7/argreg-check.json；约 3% 的直接调用传入被调函数不读的寄存器，前提无法核对，未采用）。`relocated/route_try.py <程序> <根> <位点> [步数] [秒数]` 是一次定向长预算路线搜索（SLICED_SOLVER，结果只作诊断，不入账）。`relocated/out7/fmtguard-typing-ceiling.json` 记录“所有参数都可能是 Formatter”的试算上限及其做法（fmtguard 的一个改写副本，只用于估计，未保留）。本轮被取代的账本、报告与中间结果在 `superseded-20261216.tar.zst`（索引 `superseded-20261216.index.json`，149 个文件解压后逐个核对哈希）。`reclose.py` 由 rangedead 与 fmtguard 调用，按 certify.py 的规则去掉死边后重算可达集；不去边时与原生闭包逐槽相同。

`relocated/fxa.py`、`fxl.py`、`gen_ipcp_fx.py`（生成 `ipcp_fx.py`）是全程序值分析的试验版本，结果不入账，原因见 REPORT。`showfn.py`、`shapepeek.py`、`callers.py` 是查看函数与调用链的辅助脚本。`repair.py` 新增两个可选开关：`HEAP_FRESH=1`（路线起点处堆游标取 0）与 `SLICED_SOLVER=1`（缓存模型的求解器）。

## 从入口的上下文敏感抽象解释（本轮新增）

在 `callx-memory-paths/` 下运行。PyPy（Homebrew `pypy3.12`）比 CPython 快；结果与解释器无关。

证据树保留每个计入结果所用的解释器版本，账本按哈希核对：

- `relocated/absint-5e6bd260.py`、`relocated/absint-72e784a4.py`：早期版本，同一函数第三次嵌套起以未知参数分析；配旧核对脚本 `relocated/ai_validate-v1.py`（按槽核对）；
- `relocated/absint.py`（v9）：嵌套调用不再以未知参数重分析，只受 VM 的 64 层调用上限约束；寄存器值按（槽，调用深度）记录；
- `relocated/absint-v10.py`：再加整数区间、带上界的栈指针与有界的栈改写、按判别值的状态分组、首次分配命名，以及深度 ≥ 24 处按帧平移复用分析结果（前提 F）；
- `relocated/absint-v11.py`：出口分组也按判别值贪心选键；
- `relocated/absint-v12.py`：只含非空指针与只含零的单元算作两个判别值（指针 niche）；
- `relocated/absint-v13.py`：低字节相同的取值算作同一标签，分组的后备键，记录的取值超过 96 个原子时记其加宽；
- `relocated/absint-v14.py`：分区预算可调（`AIPARTMAX`、`AISMALLMAX`、`AITAGMAX`，`AIPRECISE` 列出保留完整预算的函数），默认与 v13 相同；
- `relocated/absint-v15.py`：常数 or/xor 保留已知低位，出口分组的候选键也包括返回的 r0。

`AIRELMIN` 按程序设为轨迹中最深调用深度加一（[trace_depth.py](relocated/trace_depth.py)，结果在 out7/trace-depth.txt（`relocated/out7/trace-depth.txt`）），各结果的 `settings` 记录实际取值。

v9 起配合按深度核对的 `relocated/ai_validate.py`，摘要记录它的哈希。

```sh
# 每个程序：抽象解释（乐观模式：目标未知的 CALLX 只记录不展开），按（槽，深度）记录读取的寄存器值
AIOUT=relocated/out7/absint-run AIVALS=1 AIFALLBACK=0 AILIMIT=100000000 pypy3 relocated/absint-v11.py <program>
# 全部轨迹逐行核对；写 relocated/out7/absint/<program>.json（passes 为真才计入）
python3 relocated/ai_validate.py relocated/out7/absint-run relocated/out7/absint <program>
sh rebuild-ledger.sh        # --absint relocated/out7/absint；重建时核对结果文件、解释器与核对脚本的哈希
```

早期版本的结果（taurusfi 用 `AIJOIN=all`，其余用默认设置）配 `relocated/ai_validate-v1.py`。各结果的设置记录在原始结果的 `settings` 里。

计入条件（`passes`）：

- 运行状态为 ok，堆不动点收敛；
- 没有目标未知的 CALLX；
- 轨迹中没有未到达的槽；按深度核对时，每个执行到的（槽，深度）都被分析到；没有未预测的 CALLX 目标；
- 被读取的寄存器值都落在该处（按深度核对时为该槽与深度）的精确值内；
- 没有无法界定地址的栈存储。

本轮的开发副本、调试脚本、批次日志与核对摘要，以及被取代的 REPORT、RECOVERY 与账本副本，在 `absint-scratch-20261217.tar.zst`（索引 `absint-scratch-20261217.index.json`，988 个文件解压后逐个核对哈希，0 例外）。未计入账本的原始运行结果可由解释器版本与结果里的 `settings` 重现，已删除；计入的原始结果在 `relocated/out7/absint-run/`。

调试用的环境变量（不影响计入的结果）：

- `AIDEBUG=<pc,...>` 打印该处各上下文的寄存器；`DMEM=-16,-8` 同时打印栈单元，`DDEPTH=<d>` 只看该深度，`DONLYT=<r>` 只看该寄存器未知的上下文，`DCHAIN=1` 打印激活链，`DPTR=<r>:<off>/<off>` 打印寄存器所指的栈单元；
- `DRES=<fn>`（配 `DRESLO`、`DRESK`）：打印函数的出口分组与效果；
- `DHW=<对象名片段>`：打印写入该堆对象的未知值；`DWILD=<值>`：打印把该值写进通配集合的存储；`DSMASH=<帧>`：打印改写该帧的位置；`DCOL=<fn>`：打印函数内的状态合并。

## 按程序语义推导的入口执行见证（本轮新增）

推导脚本在 `../callx-synthetic-exec/witness/tools/`（说明见 `witness/README.md`），输出在 `witness/w1/<程序>/`：`seeds/` 是重放器 `--realize` 写出的主网种子，`fixtures/` 是推导出的夹具，`result.json` 是 steer 格式的命中表。

```sh
X=$E/../callx-synthetic-exec
cd "$X/witness/tools"
python3 runrec.py dexlab deposit_all_zero 8391,8405 4          # 池子 mint 的 supply 置 0 的 DepositAllTokenTypes
python3 runrec.py dexlab deposit_single_zero 9742 3            # supply 置 0 的 DepositSingleTokenTypeExactAmountIn
python3 runrec.py dexlab initialize 6587,6694,6702,12011 8     # 以池子自身状态构造的 Initialize（种子前 8 个账户不能有签名者）
FEES=25,10000,5,10000,0,0,20,100 python3 runrec.py orca-v2 initialize 7291,7394,7408,11052 30   # orca-v2 约束要求的费率
python3 collect.py                                             # 每个位点留一个夹具，写 result.json
cd "$X/concolic" && python3 -B verify_hits.py --runs "$X/witness/w1" --out "$X/concolic/verify-w1"   # 28 处确认、0 失败（--out 用绝对路径：相对路径会让重放目录多嵌一层，校验报 not_reproduced）
```

其余程序与位点的组合见 `collect.py` 的 `SITES`。saros-amm 1570 用 `recipes.retag`，令 `recipes.TAG = 6`（SwapExactOut）。`rebuild-ledger.sh` 自动读入 `concolic/verify-w1/ledger.jsonl`。

加入新轨迹后，6 个程序的抽象解释结果重新核对，全部仍通过：

```sh
cd "$E" && python3 -B relocated/ai_validate.py relocated/out7/absint-run /tmp/val dexlab fluxbeam orca-v2 penguin saros-amm stepn
```

核对摘要已替换进 `relocated/out7/absint/`；旧摘要见本轮归档。

## UTF-8 不变量排除（本轮新增）

```sh
cd "$E"
python3 -B relocated/utf8dead.py <程序...>     # 写 relocated/out7/utf8dead/<程序>.json；本轮对全部 52 个仍有上界位点的程序运行
sh rebuild-ledger.sh                           # --utf8-dead relocated/out7/utf8dead：utf8_invariant_unreachable
```

`STR_DEBUG_SHAPES` 列出 16 种已读过的形状，每种注明读的是哪个程序的哪份副本：`<str as Debug>::fmt` 11 种，`PadAdapter::write_str` 3 种，`Formatter::write_formatted_parts` 2 种。新工具链编出的形状不会自动计入，需要先读一份副本再加入。

## 局部字段不变量（本轮新增）

```sh
cd "$E"
python3 -B relocated/backiter.py      # 写 relocated/out7/backiter/phoenix.json（流敏感常量传播、写入范围、轨迹与闭包核对）
sh rebuild-ledger.sh                  # --local-invariant relocated/out7/backiter：local_invariant_unreachable
```

函数列表（12 个遍历、4 份 `next()`、memcpy）写在脚本里；`extents` 字段记录算出的被调函数写入范围。

## panic 信息（本轮新增）

```sh
cd "$E"
python3 -B relocated/panicmsg.py <程序...>   # 写 relocated/out7/panicmsg/<程序>.json；本轮对全部 52 个程序运行
sh rebuild-ledger.sh                         # --panic-message relocated/out7/panicmsg：panic_message_unreachable
```

## 常量种类的 io::Error（本轮新增）

```sh
cd "$E"
python3 -B relocated/iokind.py <程序...>     # 写 relocated/out7/iokind/<程序>.json；本轮对全部 52 个程序运行
sh rebuild-ledger.sh                         # --io-kind relocated/out7/iokind：io_kind_unreachable
```

## Debug 构造器的美化分支（本轮新增）

```sh
cd "$E"
python3 -B relocated/builderalt.py <程序...>  # 读 out7/fmtguard 的 spec_extent、标志偏移与缓冲区布局；写 out7/builderalt/<程序>.json
sh rebuild-ledger.sh                          # --builder-alt relocated/out7/builderalt：formatter_builder_unreachable
```

## vtable 只向上放行（本轮新增）

```sh
cd "$E"
python3 -B relocated/vtup.py <程序...>   # reclose_up.py 与 reclose.py 比较；静态与轨迹核对前提 U；写 out7/vtup/<程序>.json
sh rebuild-ledger.sh                     # --vtable-upward relocated/out7/vtup：vtable_upward_unreachable
```

## 结果出参的标签守卫（本轮新增）

```sh
cd "$E"
python3 -B relocated/vtguard_run.py <程序...>   # 写 out7/vtguard/<程序>.json：预测、轨迹核对、可结算的未决位点
python3 -B relocated/fmtguard_g.py <程序...>    # specdead_g 子类重跑 specdead + fmtguard，写 out7/specdead-g、out7/fmtguard-g
sh rebuild-ledger.sh                            # --vtguard relocated/out7/vtguard、--fmt-guard-g relocated/out7/fmtguard-g
```

`fmtguard_g.py` 只把本程序的 specdead 读取与 fmt-ptr-loads 写入重定向到 -g 目录，原有结果不变，可以并行跑。

## 链上 IDL 引导的入口执行见证（本轮新增）

```sh
cd "$X/witness/tools"
python3 -B idl_fetch.py <程序 id> ../idl/<程序>.json            # 公开的 Anchor IDL 账户
python3 -B ata_sweep.py <程序...>                               # 已实现种子 + ATA 重新推导，命中开放位点才保留
cd "$X/mainnet" && python3 -B kind_collect.py m3 perena --addr <LP mint PDA> --kinds <判别符,...>
cd "$X/witness/tools" && python3 -B perena_recipes.py ../idl/perena.json
python3 -B collect2.py perena moonit                            # 每个位点留一个夹具，保留整条推导链，写 result.json
# 仓位历史：getProgramAccounts（判别符 memcmp、dataSlice 长度 0）抽样仓位地址，再按地址取签名历史
cd "$X/mainnet" && python3 -B kind_collect.py m4 <程序> --addr-file <仓位地址.txt> --sig-limit 25 --kinds <判别符,...>
python3 -B prestate.py <程序> m4                                 # 交易前余额为 0 的签名者置为不存在，写 m4p/
cd "$X/witness/tools" && python3 -B newseeds.py <程序> m4 ../idl/<程序>.json   # ata_fix + pda_fix（签名者种子的 PDA、NFT 余额 1）
python3 -B hook_dbc.py "$X/witness/w2"                          # meteora-dbc：TransferHookPool + 钩子扩展 -> ProgramError::Custom
python3 -B hook_dlmm.py "$X/witness/w2"                         # meteora-dlmm：swap2 的 TransferHookX/Y 切片
python3 -B hook_orca.py                                         # orca-whirlpool：返回 Custom，但不执行开放位点（只作记录）
python3 -B collect2.py stabble-clmm meteora-dbc meteora-dlmm
cd "$X/concolic" && python3 -B verify_hits.py --runs "$X/witness/w2" --out "$X/concolic/verify-w2"   # 21 处确认、0 失败
cd "$E/relocated" && python3 -B specloop_sites.py                # 各程序 core::fmt::write 里显式规格 CALLX 的开放位点与规格表数
# 租金修正扫描（0 处）：非签名账户的 lamports 补到重放器的免租下限
cd "$X/witness/tools" && python3 -B rent_sweep.py <程序...>
# concolic 第 c6 轮（0 处命中）：仓位指令的深层种子
cd "$X/witness/tools" && python3 -B mk_w2seeds.py <程序> m4 ../idl/<程序>.json 20000   # 写 witness/w2seeds 与 concolic/seeds-w2
cd "$X/concolic" && STEER_SEEDS=w2 python3 -B steer.py <程序> --out "$X/concolic/c6" --budget 1500
```

c6 的整理：byreal（112 个种子）、stabble-clmm（68）、pancakeswap（61）都是 0 处命中。
- 夹具已冷归档为 `concolic/c6-fixtures.tar.zst`（596 个，索引 `c6-fixtures.index.json`，解压后逐个核对哈希）。
- 种子夹具已冷归档为 `concolic/seeds-w2-fixtures.tar.zst`（236 个，索引 `seeds-w2-fixtures.index.json`，同样核对）。
- 重放输出 `c6/*/runs`（387 MiB）与种子轨迹 `concolic/seeds-w2`、`witness/w2seeds`（310 MiB）可由上面的命令重现，已删除。

`--out` 必须是绝对路径（相对路径会在重放目录下解析，结果是 `not_reproduced`）。`ata_fix` 跳过在根夹具里出现两次的账户。

## io::Error Debug 的 Custom 分支（本轮新增）

```sh
cd "$E"
python3 -B relocated/iocustom.py <程序...>   # 写 out7/iocustom/<程序>.json：配对核对、死边、reclose_up 下的排除
sh rebuild-ledger.sh                         # --io-custom relocated/out7/iocustom：io_custom_unreachable
```

## DebugTuple 单字段空名的逗号与接入守卫读法的构造器美化分支（本轮新增）

```sh
cd "$E"
python3 -B relocated/tuplecomma.py <程序...>   # 写 out7/tuplecomma/<程序>.json：守卫、逐调用者的检查、死边、reclose_up 下的排除
# 第六次运行：fmtguard.py 的污点检查按前提 O 放宽后，对原来卡在这里的 8 个程序重跑
python3 -B relocated/fmtguard_g.py bonkswap byreal pancakeswap raydium-launchlab stabble-clmm stabble-stable stabble-weighted whalestreet
# 普通 fmtguard 没有作用范围的程序：用 out7/fmtguard-g 的作用范围，写 out7/builderalt-g
python3 -B relocated/builderalt_g.py alphaq metadao-futarchy meteora-damm-v2 meteora-dlmm orca-whirlpool bonkswap byreal pancakeswap raydium-launchlab stabble-clmm stabble-stable stabble-weighted whalestreet
python3 -B relocated/builderalt.py <程序...>      # 直接传入的 Formatter 也检查（BUILDERALT_DIRECT=0 恢复旧行为）
python3 -B relocated/tuplecomma.py <程序...>      # 读上面各类别的死边；先跑 builderalt/builderalt-g 再跑它
sh rebuild-ledger.sh                           # --tuple-comma relocated/out7/tuplecomma、--builder-alt-g relocated/out7/builderalt-g
```

`tuplecomma.py` 的 45 个程序清单是 open 位点里以单字节 `,` 调用 `write_str` 的程序（`comma_sites`，账本中本类别已有的行也算候选）。

代码 sha256（产出现有结果的版本）：
- `tuplecomma.py`：`f9c2f4e4…`（账本记录的 `code_sha256` 须与之相同，改动代码后要重跑）；
- `fmtguard.py`：`838afa9b…`（第七次运行：参数格槽解析与零填充修正，对 bonkswap、orca-whirlpool、pump-fun、pump-swap、serum-dex-v3、phoenix 重跑 fmtguard/fmtguard_g/builderalt(_g)/tuplecomma；其余程序的结果不受这两处改动影响）；
- `builderalt.py`：`5c27ff4a…`；
- `builderalt_g.py`：`155693a1…`。

`fmtguard_g.py`、`specdead_g.py` 仍是第五次运行的版本。

## Result 生态位从不写入的 unwrap 分支（本轮新增）

```sh
cd "$E"
python3 -I relocated/nichedead.py <程序...>   # 写 out7/nichedead/<程序>.json：候选守卫、被证明与被拒的边（被拒的附“使事实丢失的指令”）、核对结果
sh rebuild-ledger.sh                          # --result-niche relocated/out7/nichedead
```

- 三路并行跑全部 52 个有未决位点的程序，用时约 2 分钟；
- 读其他类别的死边：rangedead、fmtguard、builderalt、utf8dead、iocustom、iokind、tuplecomma、vtup、backiter、fmtguard-g、builderalt-g。那些类别改动重跑后，本类要重跑；
- `ND_NOVALIDATE=1` 只分析不核对；`ND_OUT=<目录>` 改输出目录，试验时用，避免覆盖 out7。

前提 V 的扩容例程形状清单是 `relocated/nichedead-grow-shapes.json`：

- 每种形状写明容量与指针的偏移，以及读过的函数和读到的内容；
- 新增形状前先读该函数：容量与指针只在 finish_grow 成功的路径写，失败路径调用不返回的错误处理函数或不写而返回；
- 分析会核对这种例程自身的摘要（经 r1 只写这两个单元、r1 不逃逸），不满足则不用前提，记在输出的 `grow_refused` 里。

`build_ledger.py --result-niche` 断言每份证据的 `code_sha256`、`grow_shapes_sha256` 与 relocated/ 中的文件相同，代码或清单改动后都要重跑。

现有结果的版本：

- `nichedead.py`：sha256 `7277f79d…`；
- `nichedead-grow-shapes.json`：sha256 `e15c0caa…`。

开发过程中的测量与草稿（与上面的冻结版本无关）在 /tmp/wt2，本轮结束时归档。

## bs58 与 base64 编码输出的 from_utf8（本轮新增）

```sh
cd "$E"
python3 -I relocated/asciienc.py <程序...>   # 写 out7/asciienc/<程序>.json：编码器函数、各直接调用处的字母表、死边、核对结果
sh rebuild-ledger.sh                         # --ascii-encoder relocated/out7/asciienc
```

- 读 nichedead 在内的其他类别的死边，所以要在 nichedead.py 之后运行；
- 用 nichedead.py 的分析读调用方帧里的字母表指针；
- `AE_OUT=<目录>` 改输出目录，`AE_SHAPES=<文件>` 换形状清单（试验用）。

形状清单 `relocated/asciienc-shapes.json` 的每一项记录：

- 字母表来源：编码器从 r2 读字母表指针的偏移（`alpha_word`），或编码器内 LDDW 的位置（`alpha_lddw`）；
- 编码表在字母表中的偏移（`enc_off`）；
- 失败分支边相对函数起点的位置（`err_edge`）；
- 读过的函数与读到的内容。

base64 用两项：调用方（`kind: b64-caller`，记录编码器调用 `encoder_call` 与失败分支），编码器（`kind: b64-encoder`，记录各字符集表的 LDDW 位置 `tables` 与表长）。

新增形状前先读该函数：字母表循环须覆盖交给 from_utf8 的整个范围，且有 d ≤ 57 的越界检查；base64 则须确认缓冲区来自清零分配，编码器只写表中字节与 `=`。

`build_ledger.py --ascii-encoder` 断言证据中的 `code_sha256`、`shapes_sha256`、`nichedead_sha256` 与 relocated/ 中的文件相同。

现有结果的版本：

- `asciienc.py`：`bcec21af…`；
- `asciienc-shapes.json`：`9300832d…`（5 种 bs58 形状，1 组 base64 调用方与编码器）；
- `nichedead.py`：`7277f79d…`。

## `<str as Debug>` 的单字符转义（本轮新增）

```sh
cd "$E"
python3 -I relocated/escchar.py <程序...>   # 写 out7/escchar/<程序>.json：形状、escape_debug_ext 出口边的检查、死边、核对结果
sh rebuild-ledger.sh                        # --escape-char relocated/out7/escchar
```

- 在 nichedead.py 与 asciienc.py 之后运行，读它们的死边；
- 形状清单 `relocated/escchar-shapes.json` 有两项：`<str as Debug>`（`kind: str-debug`，记录 `escape_debug_ext` 调用与死边的相对位置）和 `escape_debug_ext`（`kind: escape`，记录写 start/end 的块）；
- 旧版 std 另有两项：`<EscapeDebug as Display>`（`kind: escape-display`，Char 检查的边）与内联构造转义的 `<str as Debug>`（`kind: str-debug-b`，守卫、调用与结构位置）；只看闭包（含其他类别死边）内的调用者；
- 现有结果的版本：`escchar.py` 为 `07a13984…`，`escchar-shapes.json` 为 `5e22006e…`。

## 定向 concolic 执行与主网指令种子

脚本在 `$X/concolic/` 与 `$X/mainnet/`。它们只提出输入；证据只来自未改动的重放器重放加冻结 worker 的 `callx-trace` 校验（`verify_hits.py`）。

```sh
cd "$X/concolic"
python3 -B validate.py --extra --lengths   # 符号层核对：142 条可实现轨迹上每个符号值、分支条件与钉住条件在原输入下须与轨迹一致
python3 -B seed.py                         # 可实现化探索器语料，按与未决位点的距离各保留至多 40 个种子（seeds/）
python3 -B round.py c2 1200 8 --extra --lengths --direct   # 第二轮：只朝无需派发即可到达的位点
cd "$X/mainnet"
sh launch.sh                               # 两路采集主网指令（公开 RPC，只读；成功与失败交易交替；含内层指令）到 m1/
sh launch-pipeline.sh                      # 逐程序：realize_seeds.py 可实现化为种子（seeds-mainnet/），再跑 steer（c3）
sh round4.sh                               # c4：所有种子，朝无需派发的位点与派发所需的首个可直达槽（--roots）
sh deep.sh; sh deep-extra.sh               # 活跃且位点多的程序再取最多 150 条指令（两页签名、400 次取交易），逐程序 steer（c5）
cd "$X/concolic"
VS_JOBS=4 VS_SECONDS=900 VS_REPLAYS=4000 python3 -B ilsweep.py il1 60   # 指令数据长度扫描（本轮）：65 个程序 5,629 次重放，0 处
python3 -B verify_hits.py --runs c3 --out verify-c3b      # 每批写入新目录；verify_hits 校验全部报告的命中
python3 -B verify_hits.py --runs c4 --out verify-c4c
python3 -B verify_hits.py --runs c5 --out verify-c5b
python3 -B verify_hits.py --runs t-dexlab --out verify-t-dexlab
python3 -B closure_check.py verify-c2 verify-c3b verify-c4c verify-c5b verify-t-dexlab seeds-mainnet   # 重定位闭包反证
python3 -B archive_fixtures.py c2 c3 c4 c5 # 冷归档已结束轮次的夹具：索引、解压后逐个重算哈希，再删原件（见证谱系上的保留原位）
# 恢复：tar --zstd -xf c3-fixtures.tar.zst -C "$X/concolic"（索引 c3-fixtures.index.json 列出每个文件的 SHA-256）
python3 -B summary.py c2                   # 每轮汇总
cd "$E" && sh rebuild-ledger.sh            # 重建 final/（含 concolic/verify-*/ledger.jsonl）
python3 tiers.py                           # 证据分层与 concolic 见证的种子来源
```

`sbfsym.py` 是 concolic 回放：寄存器取自轨迹，内存按序列化输入、映像与清零的栈/堆建模，与轨迹不一致的加载以轨迹为准并丢弃相应符号（全部 142 条轨迹上未发生）。`steer.py` 按运行自身调用栈计算到未决位点的距离，先翻转运行转离位点处的分支；该分支与输入无关时，沿数据依赖找到定义其操作数的步骤，再按控制依赖（后支配）找出决定它的符号分支（`implicit.py`）；比较账户数一类的小整数时追加或去掉一个尾部账户。求解按阶段放开变量（先只放开目标读到的指令数据字节），其余变量代入记录值。`verify_hits.py` 沿 `derived` 谱系回到可实现化的根，只允许交易发送方可控的改动：指令数据及其长度；不签名、非运行时账户的数据及长度、地址、owner、lamports（≤10^15）；追加的同类尾部账户。签名者、标志、可执行位与付费者不变。

主网种子（`seeds-mainnet/`）保留全部夹具与 `source.json`：它们记录实际用到的链上状态，事后无法重新取回；轨迹只为见证根保留，其余可用重放器 `--replay` 重新生成。`chain.py` 只发送公开的程序与账户地址：`getSignaturesForAddress`、`getTransaction`、`getMultipleAccounts`。夹具用当前账户状态；路由器在同一交易内创建又关闭的代币账户，按该交易自己的代币余额以标准 SPL 布局重建（`rebuilt` 字段标明）。从不提交交易。

## 类型化派发与抽象解释的修正（本轮新增）

```sh
E=$SBF_CALLX_EVIDENCE/callx-memory-paths
cd "$E/relocated"
# 1. 类型化派发：io::Error Custom 构造点与载荷 vtable（前提 C）、anyhow 函数指针表（前提 C2），逐条轨迹核对；
#    写 out7/iotyped/<program>.json（iotyped.py）；v2 允许多路径的标签检验，写 out7/iotyped-v2/
IOT_OUT="$E/relocated/out7/iotyped" python3 -B iotyped.py <program>...
IOT_OUT="$E/relocated/out7/iotyped-v2" python3 -B iotyped-v2.py <program>...
# 2. 抽象解释 v17（v15 + AITYPED 类型化目标 + 不可能是代码地址的目标原子结束路径），设置与上一节相同；
#    运行结果里的 typed 与 typed_source（路径与哈希）说明用到了哪些类型化目标
AITYPED="$E/relocated/out7/iotyped" AIOUT="$E/relocated/out7/absint-run" AIVALS=1 AIFALLBACK=0 AILIMIT=100000000 \
  AIRELMIN=19 pypy3 -B absint-v17.py tessera-v
# 3. 逐行核对（v2 把类型化处置也算作只有上界的位点）
python3 -B ai_validate-v2.py "$E/relocated/out7/absint-run" "$E/relocated/out7/absint" tessera-v
cd "$E" && sh rebuild-ledger.sh
```

- 账本重建对用到类型化目标的运行另外核对：运行记录的 `typed_source` 文件在证据树内且哈希一致，它由保存的 `relocated/iotyped*.py` 之一产生，且其轨迹核对为 0 例外。这类程序的位点计为 `abstract_interpretation_typed_unreachable` / `abstract_interpretation_typed_target`。
- 解释器版本：`absint-v17.py`（类型化目标、出错的调用目标）、`absint-v18.py`（指针之差）、`absint-v19.py`（跨程序调用返回 0）、`absint-v20.py`（部分写入保留已知字节）、`absint-v21.py`（栈地址单元优先作分组键）、`absint-v22.py`（v18 的空区间）。运行结果的 `code_sha256` 指明所用版本，账本重建时在 `relocated/absint*.py` 中按哈希查找。
- 各程序的设置见运行结果里的 `settings`（tessera-v：v17、`AIRELMIN=19`；orca-v1：v20、`AIRELMIN=13`、`AITYPED=relocated/out7/iotyped-v2`）。
- 较大的程序用较小的分区预算：`AIDISJ=6 AIPARTMAX=6 AISMALLMAX=6 AITAGMAX=6 AIBUDGET=16 AIRELMIN=10 AILIMIT=150000000`。
- 正在运行或者有类型化目标仍未通过的程序，其原始结果不计入，也不保存在 `out7/absint-run/`。

## 账户取值推导的执行见证（本轮新增，`witness/w4`）

```sh
X=$SBF_CALLX_EVIDENCE/callx-synthetic-exec
cd "$X/witness/tools"
python3 -B perena_stables.py w4probe a46f8265d2acb63f 4 keep     # 探测集；保留的夹具移入 witness/w4/perena/fixtures
# lifinity-v1：Pyth 价格账户（第 11 个账户）的聚合价格（偏移 208，expo −8）改为 1000.0
python3 -B mutprobe.py w4probe lifinity-v1 concolic/c4/lifinity-v1/fixtures/f0f423f9f445c99c.json 11:208:00e8764817000000
python3 -B collect4.py perena lifinity-v1                         # 写 witness/w4/<program>/result.json
cd "$X/concolic" && python3 -B verify_hits.py --runs "$X/witness/w4" --out "$X/concolic/verify-w4"
```

`rebuild-ledger.sh` 经 `concolic/verify-*/ledger.jsonl` 读入 `verify-w4`。探测夹具在 `witness/w4probe`（不计入），与 `w2probe` 一样只作试验。

## 回退

- 重定位闭包：`git revert -m 1 68175cb7988d416f9d7b49dd940a48cfff8cd1fc`
- 路线修复：`git revert -m 1 ffdc7a615c8bb2aae0ce2d159b8fa62fef295842`

## 本轮草稿归档（2026-12-19）

`scratch-20261219.tar.zst`（索引 `scratch-20261219.index.json`，393 个文件，解压后逐个核对哈希）保存了 REPORT 里一些测量所用的脚本及其输出，原件在 `/tmp/wt`：
- `pe_measure*.py`：死分支的收益测量；
- `unwrap_triage.py`、`frontier_kinds.py`；
- `reclose_fpt*.py`：无头函数指针表；
- `fgx_exp.py`：fmtguard 污点放宽的试验；
- 逗号位点的分类脚本，`hook_one.py`、`probe_pda.py`、`errinfo.py` 等探针。

要复现，先 `tar --zstd -xf scratch-20261219.tar.zst -C /tmp/wt`。脚本里的路径都是绝对路径。

`scratch-20261219b.tar.zst`（索引 `scratch-20261219b.index.json`，307 个文件，解压后逐个核对哈希）保存了 Result 生态位与 ASCII 编码器两个类别开发时的草稿，原件在 `/tmp/wt2`：

- `nichedead.py`、`asciienc.py` 的开发版本（冻结版本以 relocated/ 中的为准）；
- 测量脚本：
  - `b64_measure.py`：base64 `expect` 死分支收益；
  - `dgroup_measure.py`：按错误类型去掉 unwrap 失败分支的收益，输出 `dg-*.json`；
  - `arm_rank.py`：执行边界上的 unwrap 分支，输出 `arm-rank.json`；
  - `ae_measure.py`、`ae_scan.py`：未列入的 bs58 形状；
  - `loose.py`：数据中的代码字段与表；
- 试验输出：`nd-*`、`ae-out*`；
- 每次改账本前备份的 REPORT、RECOVERY、build_ledger.py、rebuild-ledger.sh 与 confirmed.jsonl。

要复现，先 `tar --zstd -xf scratch-20261219b.tar.zst -C /tmp/wt2`。
