"""Cold public text diagnostics. No model calls, credentials, or policy changes."""

from collections import defaultdict
import json
import re
from statistics import median


def public_fields(request):
    for item in request.get("messages", request.get("input", [])):
        if not isinstance(item, dict) or item.get("role") not in ("user", "assistant"):
            continue
        body = item.get("content")
        for part in body if isinstance(body, list) else [body]:
            if isinstance(part, dict) and part.get("type") not in (
                None,
                "text",
                "input_text",
                "output_text",
            ):
                continue
            text = part.get("text") if isinstance(part, dict) else part
            if isinstance(text, str):
                yield text


def text_shape(request):
    # Count public text, not serialized field names or a language vocabulary.
    flags = set()
    for text in public_fields(request):
        if not text.isascii():
            flags.add("unicode")
        if re.search("[a-zA-Z]", text):
            flags.add("latin")
        if not flags and any(c.isdecimal() for c in text):
            flags.add("numeric")
    if "unicode" in flags:
        return "mixed" if "latin" in flags else "unicode"
    return "latin" if "latin" in flags else "numeric" if "numeric" in flags else "other"


def structure(request):
    """Group by the largest public field, never use the language of the task."""
    largest = max(public_fields(request), key=len, default="").strip()
    if largest.startswith(("[", "{")):
        try:
            if isinstance(json.loads(largest), (list, dict)):
                return "json"
        except (ValueError, RecursionError):
            pass
    lines = largest.splitlines()
    if len(lines) > 1 and any(
        sep in lines[0] and len({line.count(sep) for line in lines}) == 1
        for sep in (",", "\t", "|")
    ):
        return "table"
    return "multiline" if len(lines) > 1 else "plain"


def forecast(entries):
    """Evaluate a bias correction on unseen bodies, not the fitting sample.

    One vote per unprojected request. Alternating repetitions of the same
    body, projected requests and provider failures cannot train the model.
    This is a report, not permission to exceed a configured budget.
    """
    errors = []
    for post, control in entries:
        if (
            control is post
            and post["receipt"]
            and not post.get("failed")
            and not post.get("contextExceeded")
        ):
            errors.append(post["estimatedInput"] - post["input"])
    errors.sort()
    n = len(errors)
    result = dict(
        controls=n,
        biasTokens=median(errors) if n else None,
        rawMAE=None,
        leaveOneOutMAE=None,
    )
    if n > 1:
        # Leave each value out of a sorted vector without copying the cohort.
        residuals = []
        for i, error in enumerate(errors):
            lo, hi = (n - 2) // 2, (n - 1) // 2
            bias = (errors[lo + (i <= lo)] + errors[hi + (i <= hi)]) / 2
            residuals.append(abs(error - bias))
        result.update(
            rawMAE=sum(map(abs, errors)) / n, leaveOneOutMAE=sum(residuals) / n
        )
    return result


def report(rows):
    """Pair only unique original bodies. A projected POST is not its own control."""
    groups = defaultdict(list)
    missing = unversioned_overflows = 0
    for row in rows:
        for post in row["posts"]:
            data = post.get("coldContext")
            if not data:
                continue
            revision = post.get("reportedModelHash")
            if not revision or post.get("reportedModelChanged"):
                missing += 1
                unversioned_overflows += int(bool(post.get("contextExceeded")))
                continue
            if not (
                re.fullmatch("[0-9a-f]{64}", revision)
                and re.fullmatch("[0-9a-f]{64}", data["fullHash"])
                and type(data["reduced"]) is bool
                and all(
                    type(data[k]) is int and data[k] > 0
                    for k in ("fullEstimate", "trigger")
                )
                and type(post["receipt"]) is bool
                and type(post["estimatedInput"]) is int
                and post["estimatedInput"] > 0
                and (
                    not post["receipt"]
                    or (type(post["input"]) is int and post["input"] > 0)
                )
            ):
                raise ValueError("Invalid cold input evidence")
            key = (
                row["source"],
                row["version"],
                row["route"],
                row["protocol"],
                row["model"],
                revision,
            )
            groups[key, data["fullHash"]].append(post)

    buckets = defaultdict(list)
    for (key, _), posts in groups.items():
        controls = [p for p in posts if not p["coldContext"]["reduced"]]
        control = controls[0] if len(controls) == 1 else None
        for post in posts:
            # Bucket by original text when we have a matching reference.
            shape = (control or post)["textShape"]
            layout = (control or post).get("structure", "unknown")
            buckets[key, shape, layout].append((post, control))

    output = []
    for (key, shape, layout), entries in sorted(buckets.items()):
        errors, early, overflow, loss = [], [], [], []
        reduced = 0
        avoidable = []
        for post, control in entries:
            data = post["coldContext"]
            if post.get("contextExceeded") or post.get("providerStop"):
                overflow.append(bool(post.get("contextExceeded")))
            if post["receipt"] and not post.get("failed"):
                errors.append(post["estimatedInput"] - post["input"])
            if not data["reduced"]:
                continue
            reduced += 1
            if not control or not control["receipt"] or control.get("failed"):
                continue
            if data["fullEstimate"] != control["estimatedInput"]:
                continue
            early.append(control["input"] < data["trigger"])
            if all(k in data for k in ("window", "reserved", "envelope")):
                if (
                    not all(
                        type(data[k]) is int and data[k] >= 0
                        for k in ("window", "reserved", "envelope")
                    )
                    or data["reserved"] + data["envelope"] >= data["window"]
                ):
                    raise ValueError("Invalid target allowance")
                avoidable.append(
                    control["input"]
                    <= data["window"] - data["reserved"] - data["envelope"]
                )
            if (
                post["receipt"]
                and not post.get("failed")
                and all(
                    type(p.get("cached")) is int and 0 <= p["cached"] <= p["input"]
                    for p in (post, control)
                )
            ):
                loss.append(control["cached"] - post["cached"])
        source, build, endpoint, protocol, model, revision = key
        output.append(
            dict(
                source=source,
                build=build,
                route=endpoint,
                protocol=protocol,
                model=model,
                reportedModelHash=revision,
                shape=shape,
                structure=layout,
                calibration=forecast(entries),
                reservePairs=len(avoidable),
                fitBeforeReductionRate=sum(avoidable) / len(avoidable)
                if avoidable
                else None,
                posts=len(entries),
                measured=len(errors),
                # Positive bias means overestimating. These are observations, not
                # a multiplier to apply to the next unseen input.
                medianBias=median(errors) if errors else None,
                meanAbsoluteError=sum(map(abs, errors)) / len(errors)
                if errors
                else None,
                reduced=reduced,
                paired=len(early),
                earlyClipRate=sum(early) / len(early) if early else None,
                knownStops=len(overflow),
                overflowRate=sum(overflow) / len(overflow) if overflow else None,
                cachePairs=len(loss),
                cacheLossTokens=sum(loss) if loss else None,
            )
        )
    return dict(
        buckets=output, unversioned=missing, unversionedOverflows=unversioned_overflows
    )
