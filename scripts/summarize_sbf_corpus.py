"""Compare two pinned SBF qualification reports without losing failed rows."""

import argparse
import csv
import json
from pathlib import Path

try:
    from .run_sbf_corpus import STAGES, callx_site_coverage
except ImportError:
    from run_sbf_corpus import STAGES, callx_site_coverage


def callx_conditions(report):
    return tuple(report["identity"].get(key) for key in
                 ("callx_input_precondition", "callx_heap_precondition",
                  "callx_runtime_precondition"))


def comparable(before, after, *, callx_contracts=False):
    for key in ("manifest_sha256", "expected_artifacts", "budgets"):
        if before["identity"][key] != after["identity"][key]:
            raise ValueError("comparison inputs differ: " + key)
    def inventory(report):
        return sorted((r["file"], r["sha256"], json.dumps(r["profile"], sort_keys=True))
                      for r in report["artifacts"])
    if inventory(before) != inventory(after):
        raise ValueError("artifact identities or runtime profiles differ")
    if callx_contracts:
        if before["identity"]["worker_sha256"] != after["identity"]["worker_sha256"]:
            raise ValueError("CALLX contract comparison requires the same worker")
        if callx_conditions(before) == callx_conditions(after):
            raise ValueError("CALLX analysis conditions are identical")
        if any("callx-contexts" not in row["requests"] for report in (before, after)
               for row in report["artifacts"] if row["integrity"] == "passed"):
            raise ValueError("missing CALLX request in contract comparison")
    elif callx_conditions(before) != callx_conditions(after):
        raise ValueError("CALLX analysis conditions differ; use --callx-contracts")
    elif [(r["file"], sorted(r["requests"])) for r in before["artifacts"]] != [
            (r["file"], sorted(r["requests"])) for r in after["artifacts"]]:
        raise ValueError("request scopes differ")
    expected = before["identity"]["expected_artifacts"]
    if len(before["artifacts"]) != expected or len(after["artifacts"]) != expected:
        raise ValueError("incomplete comparison inventory")
    if len({r["file"] for r in before["artifacts"]}) != expected:
        raise ValueError("duplicate artifacts in comparison inventory")


def state(row, kind, stage):
    return row.get("requests", {}).get(kind, {}).get("stages", {}).get(stage, {}).get("state", "not_run")


def reason(request, stage):
    details = request["stages"].get(stage, {}).get("details", {})
    message = details.get("error")
    if message and "output_bytes" in details:
        message += f" ({details['output_bytes']} bytes)"
    if message:
        return message
    if request.get("stop_reason"):
        return request["stop_reason"]
    if request.get("signal"):
        return f"signal {request['signal']}"
    error = request["stages"].get("analysis_error", {}).get("details", {}).get("error")
    return error or "see request stderr and stage events"


def make_report(before, after, before_path, after_path):
    comparable(before, after)
    count = after["identity"]["expected_artifacts"]
    budgets = after["identity"]["budgets"]
    lines = ["# SBF corpus 修复前后覆盖结果", "",
             f"固定输入：{count} 个；HEAD：`{after['identity']['head']}`。", "",
             f"修复前 worker SHA-256：`{before['identity']['worker_sha256']}`。", "",
             f"修复后 worker SHA-256：`{after['identity']['worker_sha256']}`。", "",
             "输入 SHA-256、runtime profile、请求超时、内存、输出预算及并发配置已比对一致。", "",
             f"预算：每请求 {budgets['timeout_seconds_per_request']} 秒；采样 RSS 上限 {budgets['sampled_rss_bytes_per_request']} bytes；输出上限 {budgets['output_bytes']} bytes；并发 {budgets['jobs']}。", "",
             "| 阶段 | 修复前通过 | 修复后通过 |", "| --- | ---: | ---: |"]
    phases = [(s, "analysis", s) for s in STAGES] + [(s + " 输出", s, s) for s in ("llvm", "c", "rust")]
    for label, kind, stage in phases:
        passed = [sum(state(r, kind, stage) == "passed" for r in report["artifacts"])
                  for report in (before, after)]
        lines.append(f"| {label} | {passed[0]}/{count} | {passed[1]}/{count} |")
    lines += ["", "阶段通过表示相应生产分析/输出过程完成。verification 为 requisite policy；独立官方 VM 验证不在本次扫描中。C/Rust 编译与实际程序执行未作为该表的通过条件。", "",
              "LLVM 阶段包含模块生成、verifyModule 和文本导出。输出大小超限发生在模块验证之后；超时或内存终止不能据此断言模块验证完成。", "",
              "## 修复后仍未通过的请求", "",
              "| 样本 | 请求 | 阶段 | 结果 | 具体原因 |", "| --- | --- | --- | --- | --- |"]
    failed = []
    for row in after["artifacts"]:
        if row["integrity"] != "passed":
            failed.append((row["name"], "integrity", "integrity", "failed", row.get("error", "")))
            continue
        for kind, request in row["requests"].items():
            active_failures = [(s, x) for s, x in request["stages"].items()
                               if x["state"] not in ("passed", "not_run") and s != "analysis_error"]
            for stage, value in active_failures:
                failed.append((row["name"], kind, stage, value["state"], reason(request, stage)))
            if not active_failures and request.get("process_state") != "passed":
                failed.append((row["name"], kind, "process", request["process_state"], reason(request, "process")))
            compilation = request.get("compilation", {})
            if compilation.get("state", "not_run") not in ("passed", "not_run"):
                failed.append((row["name"], kind, "compilation", compilation["state"],
                               compilation.get("stop_reason") or compilation.get("stderr_path", "compiler failed")))
    for fields in failed:
        lines.append("| " + " | ".join(str(x).replace("|", "\\|").replace("\n", " ") for x in fields) + " |")
    if not failed:
        lines.append("| 无 | | | | |")
    lines += ["", "## 全部样本", "",
              "| 样本 | 分析到 Solana | LLVM 输出 | C 输出 | Rust 输出 |", "| --- | --- | --- | --- | --- |"]
    for row in after["artifacts"]:
        states = [state(row, "analysis", "solana"), *[state(row, k, k) for k in ("llvm", "c", "rust")]]
        lines.append("| " + " | ".join([row["name"], *states]) + " |")
    lines += ["", "## 原始证据", "", f"- 修复前：{before_path}", f"- 修复后：{after_path}",
              "- 每个 request 保留准确命令、stage events、stderr、signal/预算状态和输出 SHA-256。", ""]
    return "\n".join(lines), failed


def missing_measurement(row, label, kind, fallback):
    request = row["requests"].get(kind, {})
    missing = request.get("process_state", row["integrity"])
    if missing == "passed":
        missing = state(row, kind, kind)
        if missing == "passed":
            missing = fallback
    return (row["name"], label, kind, missing, request.get("stop_reason") or row.get("error") or missing)


# Kind, heading, note, count column and whether the host contract applies.
CLOSURE_QUERIES = (
    ("callx-entry-closure", "独立入口查询",
     "组号与上表顺序一致。入口查询只采用宿主返回约定，不采用上下文查询的输入和堆条件。"
     "仅闭合的查询证明不可达；不与 MedIR 的计数相加。", "入口不可达位点", True),
    ("callx-relocated-closure", "重定位代码地址闭包",
     "组号与上表顺序一致。该查询不采用运行时约定，而以两条前提为条件：CALLX 目标是映像中逐字出现的"
     "代码地址，vtable 的表项只经其内部地址访问。仅闭合的查询证明不可达；与入口查询分开报告，不相加。",
     "前提下不可达位点", False),
)


def closure_comparison(reports, inventory, kind, title, note, column, host_contract):
    lines, failed = [], []
    for index, report in enumerate(reports, 1):
        rows = report["artifacts"]
        if not any(kind in row["requests"] for row in rows):
            continue
        runtime = (report["identity"].get("callx_runtime_precondition") or "默认") if host_contract else "无"
        measured = closed = excluded = 0
        for row in rows:
            request = row["requests"].get(kind, {})
            stage = request.get("stages", {}).get(kind, {})
            details = stage.get("details", {})
            if (row["integrity"] != "passed" or request.get("process_state") != "passed"
                    or stage.get("state") != "passed" or "closed" not in details
                    or "proven_unreachable" not in details):
                failed.append(missing_measurement(row, f"{index}: {runtime}", kind, "missing_entry_counts"))
                continue
            complete, count = details["closed"], details["proven_unreachable"]
            sites = inventory.get(row["file"])
            if (not isinstance(complete, bool) or type(count) is not int or count < 0
                    or (not complete and count) or (sites is not None and count > sites)):
                raise ValueError(f"invalid {kind} counts for " + row["file"])
            measured += 1
            closed += complete
            excluded += count
        total = excluded if measured else "缺少测量"
        lines.append(f"| {index} | {runtime} | {measured} | {closed} | {measured - closed} | {total} |")
    if lines:
        lines = ["", "## " + title, "", note, "",
                 f"| 组 | 宿主约定 | 成功样本 | 闭合 | 未闭合 | {column} |",
                 "| --- | --- | ---: | ---: | ---: | ---: |", *lines]
    return lines, failed


def make_contract_report(before, after, before_path, after_path):
    comparable(before, after, callx_contracts=True)
    reports = (before, after)
    labels = [" + ".join(filter(None, callx_conditions(r))) or "默认" for r in reports]
    measurements = [
        {r["file"]: counts for r in report["artifacts"]
         if (counts := callx_site_coverage(r)) is not None} for report in reports]
    paired = measurements[0].keys() & measurements[1].keys()
    inventory, unreachable = {}, {}
    for report, measured in zip(reports, measurements):
        for row in report["artifacts"]:
            if row["integrity"] != "passed":
                continue
            file = row["file"]
            # Either request can time out after MedIR has counted every site.
            counts = [measured.get(file, {}).get("sites")]
            for kind in ("callx-contexts", "callx-entry-closure"):
                stage = row["requests"].get(kind, {}).get("stages", {}).get("cfg_medir", {})
                if stage.get("state") != "passed":
                    continue
                coverage = stage.get("details", {}).get("coverage", {})
                counts.append(coverage.get("unresolved_indirect_calls"))
                dead = coverage.get("callx_sites_proven_unreachable_from_program_entry")
                if dead is not None and unreachable.setdefault(file, dead) != dead:
                    raise ValueError("same worker reported different entry reachability for " + file)
            for count in counts:
                if count is not None and inventory.setdefault(file, count) != count:
                    raise ValueError("same worker reported different CALLX site denominators for " + file)

    def ratio(rows, denominator=None):
        if not rows:
            return "缺少测量"
        if denominator is None:
            denominator = sum(r["sites"] for r in rows)
        return f"{sum(r['with_target'] for r in rows)}/{denominator}"

    identity = before["identity"]
    budgets = identity["budgets"]
    lines = ["# CALLX 条件覆盖", "",
             f"固定样本 {identity['expected_artifacts']} 个，worker SHA-256 为 `{identity['worker_sha256']}`。",
             f"并发 {budgets['jobs']}，每请求 {budgets['timeout_seconds_per_request']} 秒，"
             f"RSS 上限 {budgets['sampled_rss_bytes_per_request']} 字节，输出上限 {budgets['output_bytes']} 字节。", "",
             "分子为至少一个调用上下文具有目标证据的站点数，单值与有限集合取并集。"
             "全清单列保留超时样本的位点，不补算目标，也不把超时视为不可达。", "",
             "| 入口条件 | 取得计数的样本 | 有目标证据 / 已测站点 | 共同取得计数的样本 | 共同样本上的证据 / 站点 | 有目标证据 / 全清单 |",
             "| --- | ---: | ---: | ---: | ---: | ---: |"]
    for label, measured in zip(labels, measurements):
        full = (ratio(measured.values(), sum(inventory.values()))
                if len(inventory) == identity["expected_artifacts"] else "清单不全")
        lines.append(f"| {label} | {len(measured)} | {ratio(measured.values())} | {len(paired)} | "
                     f"{ratio([measured[f] for f in paired])} | {full} |")
    lines += ["", f"已核实 {len(inventory)}/{identity['expected_artifacts']} 个样本的静态清单，"
              f"共 {sum(inventory.values())} 个待分析位点。"]
    if unreachable:
        lines.append(f"其中 {len(unreachable)} 个样本有 MedIR 入口可达性检查，"
                     f"已证明 {sum(unreachable.values())} 个位点从程序入口不可达。")
    for label, measured in zip(labels, measurements):
        pending = sum(n for f, n in inventory.items() if f not in measured)
        unknown = sum(r["sites"] - r["with_target"] for r in measured.values())
        lines.append(f"{label}模式已测位点中有 {unknown} 个尚无目标证据，"
                     f"已核实清单中另有 {pending} 个位点缺少查询结果。")
    closure_failures = []
    for query in CLOSURE_QUERIES:
        query_lines, query_failures = closure_comparison(reports, inventory, *query)
        lines += query_lines
        closure_failures += query_failures
    lines += ["", "## 逐样本上下文查询", "",
              "动态调用保留回退。使用条件结果前须验证实际输入、堆映射及宿主运行时契约。", "",
              f"| 样本 | {labels[0]} | {labels[1]} |", "| --- | ---: | ---: |"]
    after_rows = {row["file"]: row for row in after["artifacts"]}
    failed = []
    for first in before["artifacts"]:
        cells = [first["name"]]
        for label, measured, row in zip(labels, measurements, (first, after_rows[first["file"]])):
            if row["file"] in measured:
                cells.append(ratio([measured[row["file"]]]))
                continue
            failure = missing_measurement(row, label, "callx-contexts", "missing_site_counts")
            cells.append(failure[3])
            failed.append(failure)
        lines.append("| " + " | ".join(cells) + " |")
    lines += ["", f"第一组原始报告 `{before_path}`", "", f"第二组原始报告 `{after_path}`", ""]
    return "\n".join(lines), failed + closure_failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--callx-contracts", action="store_true",
                        help="compare CALLX site evidence under different analysis conditions on the same worker")
    args = parser.parse_args()
    before = json.loads(args.before.read_text())
    after = json.loads(args.after.read_text())
    render = make_contract_report if args.callx_contracts else make_report
    text, failed = render(before, after, args.before.resolve(), args.after.resolve())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(text)
    with args.output.with_suffix(".failures.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["artifact", "request", "stage", "state", "reason"])
        writer.writerows(failed)
    print(f"Wrote {args.output}; {len(failed)} failed stage requests retained")


if __name__ == "__main__":
    main()
