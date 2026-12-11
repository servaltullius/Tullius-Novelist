"""Check an append-only Tullius Novelist store and optionally follow a save point."""
import argparse
from bisect import bisect_left, bisect_right
from collections import deque
from dataclasses import dataclass, field
import json
import math
from pathlib import Path
import re
import sys
import zlib


ID = re.compile(r"[0-9a-f]{32}")
CRC = re.compile(rb'"([0-9a-f]{8})"}')
MAX_UINT64 = (1 << 64) - 1
QUEST_SUPPLEMENT_SOURCES = {"quest.journal": "quest.stage", "quest.instance": "quest.objective"}


class Damage(ValueError):
    pass


def number(value, minimum=0):
    return type(value) is int and minimum <= value <= MAX_UINT64


def finite_number(value):
    return (type(value) is int and abs(value) <= sys.float_info.max or
            type(value) is float and math.isfinite(value))


def identifier(value):
    return isinstance(value, str) and ID.fullmatch(value) and value != "0" * 32


def point_arg(text):
    run, sep, cutoff = text.partition(":")
    if not sep or not identifier(run) or not re.fullmatch(r"[0-9]{1,20}", cutoff):
        raise argparse.ArgumentTypeError("expected <32 lowercase hex run ID>:<cutoff>")
    value = int(cutoff)
    if not number(value):
        raise argparse.ArgumentTypeError("cutoff is outside the unsigned 64-bit range")
    return run, value


def object_fields(pairs):
    fields = {}
    for key, value in pairs:
        if key in fields:
            raise Damage(f"duplicate JSON key {key!r}")
        fields[key] = value
    return fields


def invalid_constant(value):
    raise Damage(f"invalid JSON constant {value}")


def json_value(text):
    return json.loads(text, object_pairs_hook=object_fields, parse_constant=invalid_constant)


def checked_line(raw):
    payload = raw[:-1]
    start = payload.rfind(b',"crc":')
    tail = CRC.fullmatch(payload[start + 7:]) if start >= 0 else None
    if tail is None:
        raise Damage("missing or malformed final CRC field")
    if zlib.crc32(payload[:start]) != int(tail[1], 16):
        raise Damage("CRC mismatch")
    row = json_value(payload.decode("utf-8"))
    if not isinstance(row, dict):
        raise Damage("expected a JSON object")
    return row


@dataclass
class Run:
    id: str
    character: str
    parents: list
    events: list = field(default_factory=list)
    quest_sources: dict = field(default_factory=dict)
    gaps: list = field(default_factory=list)
    last: int = 0
    ended: bool = False
    max_save_us: float = 0


def read_header(row):
    if type(row.get("schema")) is not int or row["schema"] != 1:
        raise Damage("unsupported run schema")
    run, character = row.get("run"), row.get("character")
    if not identifier(run) or not identifier(character):
        raise Damage("invalid run or character ID")
    if row.get("by") not in ("load", "newGame", "coc") or row.get("cosave") not in ("ok", "none", "unreadable"):
        raise Damage("invalid run start metadata")
    if any(not isinstance(row.get(key), str) for key in ("plugin", "runtime", "at")):
        raise Damage("missing run metadata")
    parents = row.get("from")
    if not isinstance(parents, list) or len(parents) > 8:
        raise Damage("invalid ancestor list")
    if row["by"] != "load" and parents:
        raise Damage("non-load run has ancestors")
    if (row["cosave"] == "ok") != bool(parents):
        raise Damage("co-save status disagrees with ancestors")
    if row["by"] != "load" and row["cosave"] != "none":
        raise Damage("non-load run has co-save status")
    seen = set()
    for point in parents:
        if (not isinstance(point, list) or len(point) != 2 or
                not identifier(point[0]) or not number(point[1])):
            raise Damage("invalid ancestor point")
        if point[0] in seen:
            raise Damage("duplicate run in ancestor list")
        seen.add(point[0])
    return Run(run, character, parents)


def add_row(run, row, *, check_event_payload=True):
    """Advance the run, optionally leaving event class and data checks to a reporter."""
    kind = row.get("k")
    if run.ended:
        raise Damage("line after end")
    if kind == "run":
        raise Damage("duplicate run header")
    if kind == "ev":
        seq = row.get("seq")
        if not number(seq, 1):
            raise Damage("invalid event seq")
        if seq <= run.last:
            raise Damage(f"duplicate or out-of-order seq {seq}")
        if seq != run.last + 1:
            raise Damage(f"missing seq {run.last + 1} before event {seq}")
        if not finite_number(row.get("ms")) or row["ms"] < 0:
            raise Damage("invalid event ms")
        if not finite_number(row.get("gt")):
            raise Damage("invalid event gt")
        if not isinstance(row.get("t"), str):
            raise Damage("invalid event fields")
        if check_event_payload and (not isinstance(row.get("d"), dict)
                                    or row.get("c") not in ("critical", "normal", "low", "detail")):
            raise Damage("invalid event fields")
        event_type = row["t"]
        source_type = QUEST_SUPPLEMENT_SOURCES.get(event_type)
        if "ref" in row or source_type is not None:
            ref = row.get("ref")
            if not number(ref, 1) or ref >= seq:
                raise Damage("invalid supplement ref")
            index = bisect_left(run.events, ref)
            if index == len(run.events) or run.events[index] != ref:
                raise Damage(f"ref {ref} does not point to an earlier event in this run")
            if source_type is not None and run.quest_sources.get(ref) != source_type:
                raise Damage(f"{event_type} ref {ref} must point to {source_type}")
        run.events.append(seq)
        if event_type in QUEST_SUPPLEMENT_SOURCES.values():
            run.quest_sources[seq] = event_type
        run.last = seq
    elif kind == "gap":
        lo, hi, counts = row.get("first"), row.get("last"), row.get("n")
        if (not number(lo, 1) or lo != run.last + 1 or not number(hi, lo) or
                not isinstance(counts, dict) or not counts or
                any(not number(n, 1) for n in counts.values()) or sum(counts.values()) != hi - lo + 1):
            raise Damage("invalid gap bounds or counts")
        reason = row.get("reason", "queue")
        if reason not in ("queue", "budget", "oversize"):
            raise Damage("invalid gap reason")
        run.gaps.append((lo, hi, reason))
        run.last = hi
    elif kind == "save":
        cutoff = row.get("cutoff")
        if not number(cutoff) or cutoff > run.last:
            raise Damage("save cutoff exceeds recorded seq")
        if cuts_gap(run, cutoff):
            raise Damage("gap crosses save cutoff")
        if not isinstance(row.get("name"), str) or not isinstance(row.get("at"), str):
            raise Damage("invalid save metadata")
        for metric in ("saveUs", "writeUs"):
            if metric in row and (not finite_number(row[metric]) or math.copysign(1, row[metric]) < 0):
                raise Damage(f"invalid save {metric}")
        run.max_save_us = max(run.max_save_us, row.get("saveUs", 0))
    elif kind == "end":
        if not number(row.get("last")) or row["last"] != run.last:
            raise Damage("end last mismatch")
        if row.get("reason") not in ("load", "newGame", "revert"):
            raise Damage("invalid end reason")
        run.ended = True
    else:
        raise Damage(f"unknown record kind {kind!r}")


def read_run(path):
    run = None
    with path.open("rb") as source:
        for number_in_file, raw in enumerate(source, 1):
            try:
                if not raw.endswith(b"\n"):
                    if run is not None and run.ended:
                        raise Damage("partial line after end")
                    break
                row = checked_line(raw)
                if run is None:
                    if row.get("k") != "run":
                        raise Damage("missing run header")
                    run = read_header(row)
                    if path.stem.rpartition("-")[2] != run.id:
                        raise Damage("file name run ID does not match header")
                else:
                    add_row(run, row)
            except (ValueError, UnicodeError, RecursionError) as error:
                raise Damage(f"{path.name}:{number_in_file}: {error}") from error
    # A process can die between creating the file and completing its first line.
    return run


def cuts_gap(run, cutoff):
    index = bisect_right(run.gaps, (cutoff + 1,))
    return index > 0 and cutoff < run.gaps[index - 1][1]


def check_cutoff(run, cutoff):
    if run.ended and cutoff > run.last:
        raise Damage(f"cutoff {cutoff} exceeds ended run {run.id} last {run.last}")
    if cuts_gap(run, cutoff):
        raise Damage(f"cutoff {cutoff} splits a gap in run {run.id}")


def check_graph(runs):
    incoming = dict.fromkeys(runs, 0)
    for run in runs.values():
        for parent_id, cutoff in run.parents:
            if (parent := runs.get(parent_id)) is not None:
                if parent.character != run.character:
                    raise Damage(f"cross-character ancestry {run.id} -> {parent_id}")
                check_cutoff(parent, cutoff)
                incoming[parent_id] += 1
    ready = deque(run for run, count in incoming.items() if count == 0)
    visited = 0
    while ready:
        run = runs[ready.popleft()]
        visited += 1
        for parent, _ in run.parents:
            if parent in incoming:
                incoming[parent] -= 1
                if incoming[parent] == 0:
                    ready.append(parent)
    if visited != len(runs):
        suspect = next(run for run, count in incoming.items() if count)
        raise Damage(f"ancestry cycle involving {suspect}")
    for run in runs.values():
        if run.parents and (parent := runs.get(run.parents[0][0])) is not None:
            tail = run.parents[1:]
            if tail != parent.parents[:len(tail)]:
                raise Damage(f"ancestor tail differs from parent {parent.id} for run {run.id}")


def read_store(root, allow_missing=False):
    try:
        marker = json_value((root / "store.json").read_text(encoding="utf-8"))
    except FileNotFoundError:
        if allow_missing:
            return {}
        raise
    if not isinstance(marker, dict) or type(marker.get("schema")) is not int or marker["schema"] != 1:
        raise Damage("unsupported store schema")
    runs = {}
    for path in sorted(root.glob("runs/*/*.jsonl")):
        run = read_run(path)
        if run is not None:
            if run.id in runs:
                raise Damage(f"duplicate run ID {run.id} in {path.name}")
            runs[run.id] = run
    check_graph(runs)
    return runs


def story(runs, point):
    events = 0
    folded = rejected = 0
    segments = []
    ancestors = iter(())
    while point is not None:
        run_id, cutoff = point
        run = runs.get(run_id)
        gaps = []
        if run is None:
            gaps.append(f"gap {run_id}:1..{cutoff} (missing run)" if cutoff else f"gap {run_id}:0 (missing run)")
        else:
            events += bisect_right(run.events, cutoff)
            for lo, hi, reason in run.gaps:
                if lo > cutoff:
                    break
                hi = min(hi, cutoff)
                if reason == "budget":
                    folded += hi - lo + 1
                elif reason == "oversize":
                    rejected += hi - lo + 1
                else:
                    gaps.append(f"gap {run_id}:{lo}..{hi} (queue)")
            if run.last < cutoff:
                gaps.append(f"gap {run_id}:{run.last + 1}..{cutoff} (missing tail)")
            ancestors = iter(run.parents)
        segments.append(gaps)
        point = next(ancestors, None)
    return events, [gap for segment in reversed(segments) for gap in segment], folded, rejected


def warn_performance(root):
    try:
        health = json_value((root / "health.json").read_text(encoding="utf-8"))
        perf = health["perf"]
        for name, metrics in perf.items():
            if name == "save" and metrics["maxUs"] > 1000:
                print(f"warning: save max {metrics['maxUs']} us > 1000 us", file=sys.stderr)
            elif name not in {"save", "writeRecord", "animDrain", "poll", "quest.journal", "quest.instance",
                              "stat.baseline"} and metrics["p99us"] > 20:
                print(f"warning: {name} p99 {metrics['p99us']} us > 20 us", file=sys.stderr)
    except FileNotFoundError:
        pass
    except (ValueError, OSError, TypeError, KeyError, AttributeError) as error:
        print(f"warning: health.json unavailable: {error}", file=sys.stderr)


def main():
    # A bounded 4096-byte external event can legitimately contain over 1000 nested containers.
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 4096))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("store", type=Path)
    parser.add_argument("--point", type=point_arg)
    args = parser.parse_args()
    try:
        runs = read_store(args.store, allow_missing=args.point is not None)
        if args.point is not None and (run := runs.get(args.point[0])) is not None:
            check_cutoff(run, args.point[1])
    except (OSError, ValueError) as error:
        print(f"damage: {error}", file=sys.stderr)
        return 1
    warn_performance(args.store)
    max_save_us = max((run.max_save_us for run in runs.values()), default=0)
    if max_save_us > 1000:
        print(f"warning: recorded saveUs max {max_save_us} us > 1000 us", file=sys.stderr)
    if args.point is None:
        print(f"store OK: {len(runs)} runs")
        return 0
    events, gaps, folded, rejected = story(runs, args.point)
    print(f"story: {events} events, {len(gaps)} gaps, folded: {folded}, rejected: {rejected}")
    for gap in gaps:
        print(gap)
    return 2 if gaps else 0


if __name__ == "__main__":
    sys.exit(main())
