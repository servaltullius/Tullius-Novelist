"""Summarize TulliusNovelist menu sink timing traces."""
import argparse
from bisect import bisect_right
from collections import defaultdict
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import sys


PHASES = ("lookup", "observe", "state", "place", "emit", "baseline")
EMIT_FIELDS = ("emitBodyNs", "gameDaysNs", "recordPreNs", "recordLockNs", "recordLockedNs", "notifyNs", "recordPostNs")
SUB_FIELDS = ("entityNs", "entityCount", "keyFileNs", "keyFormatNs", "nameNs", "copyCount", "copyNs",
              *EMIT_FIELDS)
CACHE_FIELDS = ("entityCacheHits", "entityCacheMisses")
LINEAR_BUCKETS = 1024
LIMIT_NS = 20_000
TRACE_TAIL_NOTE = "종료 직전 1초 안의 호출과 유실은 파일에 없을 수 있습니다."


def timestamp(value):
    parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    return parsed.astimezone(timezone.utc) if parsed.tzinfo else parsed.replace(tzinfo=timezone.utc)


def read_stages(path):
    logs = defaultdict(list)
    with path.open(encoding="utf-8-sig") as source:
        for number, line in enumerate(source, 1):
            if not line.strip():
                continue
            try:
                at, pid, run, stage, status, *_ = line.rstrip("\r\n").split("\t")
                logs[int(pid)].append((timestamp(at), run, stage, status))
            except ValueError as error:
                raise ValueError(f"{path}:{number}: invalid AutoTest log row") from error
    timelines = {}
    for pid, rows in logs.items():
        times, stages = [], []
        active = None
        for at, run, stage, status in sorted(rows, key=lambda row: row[0]):
            if stage in ("marker", "quit"):
                active = None
            elif status == "start":
                active = (run, stage)
            elif status in ("ok", "fail", "skip") and active == (run, stage):
                active = None
            else:
                continue
            times.append(at)
            stages.append(active[1] if active else None)
        timelines[pid] = (times, stages)
    return timelines


def classify(row, preempted_lower_bound):
    wall = row["wallNs"]
    if is_preempted(wall, preempted_lower_bound):
        return "preempted"
    longest = max(PHASES, key=lambda phase: row[f"{phase}Ns"])
    elapsed = row[f"{longest}Ns"]
    if not elapsed:
        return "unattributed"
    # Earlier traces may only have the call-wide contention flag.
    stages = row.get("lockStages", ("observe", "emit", "baseline"))
    if row["contended"] and longest in stages and elapsed > wall / 2:
        return "lock"
    return longest


def preemption_times(wall, outer, cycles, hz):
    if not hz or hz <= 0 or cycles is None:
        return None, None
    residual = outer - cycles / hz * 1e9
    # Time outside Timing could account for part of the residual.
    return residual, max(0, residual - (outer - wall))


def is_preempted(wall, lower_bound):
    return lower_bound is not None and lower_bound > 0 and lower_bound >= wall / 2


def read_trace(path, timelines):
    with path.open("rb") as source:
        header = json.loads(source.readline().decode("utf-8-sig"))
        started = timestamp(header["startedUtc"])
        pid, hz = header["pid"], header["tscHz"]
        unified = header.get("schema") == 1 and "mode" in header
        if unified:
            header["dropped"] = None
        times, stages = timelines.get(pid, ((), ()))
        rows = []
        for line in source:
            if not line.strip():
                continue
            if unified and not line.endswith(b"\n"):
                header["truncatedTail"] = True
                break
            row = json.loads(line.decode("utf-8"))
            if unified:
                if row["type"] == "status":
                    header["dropped"] = row["dropped"]
                if row["type"] != "call" or row["metric"] != "menu":
                    continue
            wall = row["wallNs"]
            timed = row.get("timed", wall != 0)
            row["otherNs"] = wall - sum(row[f"{phase}Ns"] for phase in PHASES)
            if "sub" in row:
                sub = row["sub"]
                if (not isinstance(sub, dict) or any(type(sub.get(field)) is not int for field in SUB_FIELDS)
                        or any(field in sub and type(sub[field]) is not int for field in CACHE_FIELDS)):
                    raise ValueError("invalid substage counters")
                row["emitOtherNs"] = row["emitNs"] - sum(sub[field] for field in EMIT_FIELDS)
            at = started + timedelta(milliseconds=row["t"])
            index = bisect_right(times, at) - 1
            outer = row["outerNs"] if hz and hz > 0 and row["cycles"] is not None else wall
            residual, preempted_lower_bound = preemption_times(wall, outer, row["cycles"], hz)
            rows.append(dict(row, trace=str(path), pid=pid, utc=at.isoformat().replace("+00:00", "Z"),
                             stage=stages[index] if index >= 0 else None, timed=timed, residualNs=residual,
                             descheduledNs=max(0, residual) if residual is not None else None,
                             timingPreemptedLowerBoundNs=preempted_lower_bound, cpuChanged=row["cpu0"] != row["cpu1"],
                             classification=classify(row, preempted_lower_bound) if timed and wall > LIMIT_NS else None))
    return dict(header, trace=str(path)), rows


def nearest_rank(n, percentile):
    return (n * percentile + 99) // 100


def statistics(values):
    ordered = sorted(values)
    n = len(ordered)
    maximum = ordered[-1] / 1000 if n else 0

    def percentile(p):
        if not n:
            return 0
        rank = nearest_rank(n, p)
        us = (ordered[rank - 1] + 999) // 1000
        if us > LINEAR_BUCKETS:
            us = LINEAR_BUCKETS << ((us - 1) // LINEAR_BUCKETS).bit_length()
        return min(us, maximum)

    return dict(n=n, p50us=percentile(50), p95us=percentile(95), p99us=percentile(99), maxUs=maximum)


def summarize(paths, timelines, top):
    headers, rows = [], []
    for path in paths:
        try:
            header, calls = read_trace(path, timelines)
        except (KeyError, ValueError, TypeError, OverflowError) as error:
            raise ValueError(f"{path}: invalid menu trace: {error}") from error
        stats = statistics(call["wallNs"] for call in calls if call["timed"])
        headers.append(dict(header, n=stats["n"], p99us=stats["p99us"]))
        rows.extend(calls)
    groups = defaultdict(list)
    for row in rows:
        if row["timed"]:
            menu = row["menu"]
            address = row.get("address") if menu is None else None
            groups[(menu, address, row["opening"])].append(row)
    menus = []
    ordered = sorted(groups, key=lambda key: (key[0] or "", key[1] or "", not key[2]))
    for menu, address, opening in ordered:
        calls = groups[(menu, address, opening)]
        summary = dict(statistics(call["wallNs"] for call in calls), menu=menu, opening=opening)
        if address is not None:
            summary["address"] = address
        samples = [call["sub"] for call in calls if "sub" in call]
        if samples:
            means = {field: sum(sample[field] for sample in samples) / len(samples) for field in SUB_FIELDS}
            for field in CACHE_FIELDS:
                values = [sample[field] for sample in samples if field in sample]
                if values:
                    means[field] = sum(values) / len(values)
            summary["sub"] = dict(n=len(samples), means=means)
        menus.append(summary)
    rows.sort(key=lambda row: row["wallNs"], reverse=True)
    return dict(traces=headers, overall=statistics(row["wallNs"] for row in rows if row["timed"]), menus=menus,
                slowest=rows[:top], over20us=[row for row in rows if row["classification"]])


def menu_name(row):
    return row["menu"] if row["menu"] is not None else row.get("address", "<unknown>")


def print_report(report):
    if any(trace.get("schema") == 1 and "mode" in trace for trace in report["traces"]):
        print(TRACE_TAIL_NOTE)
    for trace in report["traces"]:
        hz = trace["tscHz"]
        print(f"{trace['trace']} (PID {trace['pid']}, dropped={trace['dropped']}, "
              f"tscHz={f'{hz:.3f}' if hz else '-'}, n={trace['n']}, p99={trace['p99us']:.3f} us)")
    stats = report["overall"]
    headings = ("p50 us", "p95 us", "p99 us", "max us")
    print(f"\n{'Menu':<28} {'Action':<6} {'n':>6}" + "".join(f"{key:>11}" for key in headings))
    for row in [dict(stats, menu="All", opening=None), *report["menus"]]:
        action = "" if row["opening"] is None else "open" if row["opening"] else "close"
        values = "".join(f"{row[key]:>11.3f}" for key in ("p50us", "p95us", "p99us", "maxUs"))
        print(f"{menu_name(row):<28} {action:<6} {row['n']:>6}{values}")

    measured = [row for row in report["menus"] if "sub" in row]
    if measured:
        print("\nSubstage averages (us and counts per measured call)")
        fields = (*SUB_FIELDS, *(field for field in CACHE_FIELDS
                                 if any(field in row["sub"]["means"] for row in measured)))
        columns = [(field, field.removesuffix("Ns")) for field in fields]
        print(f"{'Menu':<28} {'Action':<6} {'sub n':>6}" +
              "".join(f" {label:>12}" for _, label in columns))
        for row in measured:
            sub = row["sub"]
            action = "open" if row["opening"] else "close"
            values = [f"{sub['means'][field] / (1000 if field.endswith('Ns') else 1):.3f}"
                      if field in sub["means"] else "-" for field, _ in columns]
            print(f"{menu_name(row):<28} {action:<6} {sub['n']:>6}" +
                  "".join(f" {value:>12}" for value in values))

    def call(row):
        action = "open" if row["opening"] else "close"
        return (f"{Path(row['trace']).name} #{row['seq']} {menu_name(row)} {action} "
                f"wall={row['wallNs']} ns  stage={row['stage'] or '-'}")

    print(f"\nSlowest {len(report['slowest'])} calls")
    for row in report["slowest"]:
        print(f"  {call(row)}  {row['classification'] or '-'}")
        residual = row["residualNs"]
        lower_bound = row["timingPreemptedLowerBoundNs"]
        phases = " ".join(f"{phase}={row[f'{phase}Ns']}" for phase in PHASES)
        print(f"    {phases} otherNs={row['otherNs']} ns")
        if "sub" in row:
            values = " ".join(f"{field}={row['sub'][field]}" for field in (*SUB_FIELDS, *CACHE_FIELDS)
                              if field in row["sub"])
            print(f"    sub {values} emitOtherNs={row['emitOtherNs']}")
        print(f"    outer={row['outerNs']} ns  residual={f'{residual:.1f}' if residual is not None else '-'} ns"
              f"  Timing preemption lower bound={f'{lower_bound:.1f}' if lower_bound is not None else '-'} ns"
              f"  cpu={row['cpu0']}->{row['cpu1']} changed={row['cpuChanged']}"
              f"  timed={row['timed']} woke={row['woke']} (notified on first append) contended={row['contended']}")
    print(f"\nCalls over 20 us ({len(report['over20us'])})")
    for row in report["over20us"]:
        print(f"  {call(row)}  {row['classification']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("traces", type=Path, nargs="+", help="menutrace JSONL files")
    parser.add_argument("--stage-log", type=Path, help="TulliusNovelistAutoTest.log")
    parser.add_argument("--top", type=int, default=10, help="number of slow calls to detail (default: 10)")
    parser.add_argument("--json", action="store_true", help="output machine-readable JSON")
    args = parser.parse_intermixed_args()
    if args.top < 0:
        parser.error("--top must be nonnegative")
    try:
        report = summarize(args.traces, read_stages(args.stage_log) if args.stage_log else {}, args.top)
        if args.json:
            print(json.dumps(report, allow_nan=False))
        else:
            print_report(report)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
