"""Cold public text diagnostics. No model calls, credentials, or policy changes."""

from collections import defaultdict
import re
from statistics import median


def text_shape(request):
    # Count public text, not serialized field names or a language vocabulary.
    flags = set()
    for item in request.get("messages", request.get("input", [])):
        if not isinstance(item, dict) or item.get("role") not in ("user", "assistant"):
            continue
        body = item.get("content")
        parts = body if isinstance(body, list) else [body]
        for part in parts:
            text = part.get("text") if isinstance(part, dict) else part
            if not isinstance(text, str):
                continue
            if not text.isascii():
                flags.add("unicode")
            if re.search("[a-zA-Z]", text):
                flags.add("latin")
            if not flags and any(c.isdecimal() for c in text):
                flags.add("numeric")
    if "unicode" in flags:
        return "mixed" if "latin" in flags else "unicode"
    return "latin" if "latin" in flags else "numeric" if "numeric" in flags else "other"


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
                and all(type(data[k]) is int and data[k] > 0 for k in ("fullEstimate", "trigger"))
                and type(post["receipt"]) is bool
                and type(post["estimatedInput"]) is int
                and post["estimatedInput"] > 0
                and (not post["receipt"] or (type(post["input"]) is int and post["input"] > 0))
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
            buckets[key, shape].append((post, control))

    output = []
    for (key, shape), entries in sorted(buckets.items()):
        errors, early, overflow, loss = [], [], [], []
        reduced = 0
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
                posts=len(entries),
                measured=len(errors),
                # Positive bias means overestimating. These are observations, not
                # a multiplier to apply to the next unseen input.
                medianBias=median(errors) if errors else None,
                meanAbsoluteError=sum(map(abs, errors)) / len(errors) if errors else None,
                reduced=reduced,
                paired=len(early),
                earlyClipRate=sum(early) / len(early) if early else None,
                knownStops=len(overflow),
                overflowRate=sum(overflow) / len(overflow) if overflow else None,
                cachePairs=len(loss),
                cacheLossTokens=sum(loss) if loss else None,
            )
        )
    return dict(buckets=output, unversioned=missing, unversionedOverflows=unversioned_overflows)
