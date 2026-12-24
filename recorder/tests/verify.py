"""Run the stage 1 replay, core, crash, and independent store checks."""
import argparse
from collections import Counter
from datetime import datetime
from pathlib import Path
import json
import math
import os
import shutil
import subprocess
import sys
from tempfile import mkdtemp
import zlib


REPO = Path(__file__).resolve().parents[2]
CHECK = REPO / "tools/check_store.py"
REPORT = REPO / "tools/report_stage12a.py"
REPORT_12B = REPO / "tools/report_stage12b.py"
TRACES = Path(__file__).with_name("traces")
RUN = "a" * 32
CHARACTER = "b" * 32
PARENT = "c" * 32
MISSING = "d" * 32


def command(argv, expected=0, reason=None, quiet=False):
    if not quiet:
        subprocess.run(argv, check=True)
        return ""
    result = subprocess.run(argv, text=True, encoding="utf-8", errors="replace", capture_output=True)
    output = result.stdout + result.stderr
    if result.returncode != expected or (reason and reason not in output):
        raise ValueError(f"{argv} returned {result.returncode}, expected {expected} ({reason}):\n{output}")
    return output


def check(store, point=None, expected=0, reason=None):
    argv = [sys.executable, CHECK, store]
    if point is not None:
        argv.extend(["--point", point])
    return command(argv, expected, reason, quiet=True)


def manifest(root):
    count = gaps = 0
    for line in (root / "points.tsv").read_text(encoding="ascii").splitlines():
        store, point, code = line.split("\t")
        code = int(code)
        check(root / store, point, code, "gap " if code == 2 else None)
        count += 1
        gaps += code == 2
    return count, gaps


def crc_line(row):
    data = json.dumps(row, ensure_ascii=False, separators=(",", ":")).encode("utf-8")[:-1]
    return data + f',"crc":"{zlib.crc32(data):08x}"}}\n'.encode("ascii")


def header(run=RUN, character=CHARACTER, ancestors=()):
    return {"k": "run", "schema": 1, "plugin": "0.1.0", "runtime": "test", "run": run,
            "character": character, "by": "load" if ancestors else "coc",
            "cosave": "ok" if ancestors else "none", "from": ancestors, "at": "2026-01-01T00:00:00.000Z"}


def event(seq):
    return {"k": "ev", "seq": seq, "ms": seq, "gt": 0, "t": "level", "c": "critical",
            "d": {"value": seq, "text": 'literal ,"crc": and 한글'}}


def end(last):
    return {"k": "end", "reason": "revert", "last": last}


def fixture(base, name, lines, second=None):
    root = base / name
    runs = root / "runs/2026-01"
    runs.mkdir(parents=True)
    (root / "store.json").write_bytes(b'{"schema":1}\n')
    main = runs / f"20260101-000000-{RUN}.jsonl"
    main.write_bytes(b"".join(crc_line(row) for row in lines))
    if second is not None:
        other_id = second[0]["run"]
        (runs / f"20260101-000001-{other_id}.jsonl").write_bytes(b"".join(crc_line(row) for row in second))
    return root, main


def condition6_validation(output):
    gap = {"k": "gap", "first": 1, "last": 3, "n": {"level": 3}}
    invalid = [
        ("ended-parent-cutoff", [header(ancestors=[[PARENT, 2]])],
         [header(PARENT), event(1), end(1)], "exceeds ended run"),
        ("parent-gap-cutoff", [header(ancestors=[[PARENT, 2]])],
         [header(PARENT), gap, end(3)], "splits a gap"),
        ("ancestor-tail", [header(ancestors=[[PARENT, 0], [MISSING, 3]])],
         [header(PARENT, ancestors=[[MISSING, 4]])], "ancestor tail differs from parent"),
        ("file-name-run-id", [header(PARENT)], None, "file name run ID does not match header"),
        ("empty-ok-cosave", [dict(header(), by="load", cosave="ok")], None, "co-save status disagrees"),
    ]
    for by in ("newGame", "coc"):
        invalid.append((f"{by}-with-parent", [dict(header(ancestors=[[PARENT, 0]]), by=by)], None,
                        "non-load run has ancestors"))
    for cosave in ("none", "unreadable"):
        invalid.append((f"{cosave}-with-parent", [dict(header(ancestors=[[PARENT, 0]]), cosave=cosave)], None,
                        "co-save status disagrees"))
    for key, wrong in (("ms", "1.5"), ("gt", None)):
        missing = event(1)
        del missing[key]
        invalid.append((f"missing-{key}", [header(), missing], None, f"invalid event {key}"))
        invalid.append((f"invalid-{key}", [header(), dict(event(1), **{key: wrong})], None,
                        f"invalid event {key}"))
    for name, rows, second, reason in invalid:
        root, _ = fixture(output, name, rows, second)
        check(root, expected=1, reason=reason)

    root, path = fixture(output, "partial-after-end", [header(), end(0)])
    path.write_bytes(path.read_bytes() + b'{"k":"ev"')
    check(root, expected=1, reason="partial line after end")

    root, _ = fixture(output, "point-cutoffs", [header(), gap, end(3)])
    check(root, f"{RUN}:4", 1, "exceeds ended run")
    check(root, f"{RUN}:2", 1, "splits a gap")
    check(root, f"{RUN}:3", 2, "1 gaps")
    check(root, f"{RUN}:0", 0, "0 gaps")

    absent = output / "not-created"
    no_marker = output / "no-marker"
    no_marker.mkdir()
    for root in (absent, no_marker):
        check(root, f"{RUN}:1", 2, "missing run")
        check(root, expected=1, reason="store.json")
    print(f"condition 6 round 3: {len(invalid) + 3} new damage cases rejected, gap boundaries and missing stores checked")


def condition6(output):
    changes = [
        ("missing-seq", [header(), event(2)], None, "missing seq"),
        ("duplicate-seq", [header(), event(1), event(1)], None, "duplicate or out-of-order seq"),
        ("wrong-gap", [header(), {"k": "gap", "first": 1, "last": 2, "n": {"level": 1}}], None, "invalid gap"),
        ("wrong-end", [header(), event(1), end(0)], None, "end last mismatch"),
        ("after-end", [header(), end(0), event(1)], None, "line after end"),
        ("missing-header", [event(1)], None, "missing run header"),
        ("duplicate-header", [header(), header()], None, "duplicate run header"),
        ("duplicate-id", [header()], [header()], "duplicate run ID"),
        ("cycle", [header(ancestors=[[PARENT, 1]])], [header(PARENT, ancestors=[[RUN, 1]])], "ancestry cycle"),
        ("cross-character", [header(ancestors=[[PARENT, 0]])], [header(PARENT, "e" * 32)], "cross-character ancestry"),
    ]
    for name, rows, second, reason in changes:
        root, _ = fixture(output, name, rows, second)
        check(root, expected=1, reason=reason)
        print(f"condition 6 {name}: rejected ({reason})")
    for name, needle, new in (("crc-event", b'"value":1', b'"value":2'),
                              ("crc-final", b'"last":1', b'"last":2')):
        root, path = fixture(output, name, [header(), event(1), end(1)])
        path.write_bytes(path.read_bytes().replace(needle, new))
        check(root, expected=1, reason="CRC mismatch")
        print(f"condition 6 {name}: rejected (CRC mismatch)")

    root, path = fixture(output, "fallback", [header(ancestors=[[MISSING, 17], [PARENT, 1]]), event(1)],
                         [header(PARENT), event(1), event(2), end(2)])
    path.write_bytes(path.read_bytes() + b'{"k":"ev"')
    check(root)
    result = check(root, f"{RUN}:1", 2, "2 events, 1 gaps")
    if "missing run" not in result:
        raise ValueError(result)
    check(root, f"{PARENT}:0", 0, "0 events, 0 gaps")
    check(root, f"{RUN}:3", 2, "missing tail")
    print("condition 6 fallback: ignored partial line, resumed from older ancestor, read cutoff zero and missing tail")
    root, path = fixture(output, "partial-header", [])
    check(root, f"{RUN}:0", 2, "missing run")
    path.write_bytes(b'{"k":"run"')
    check(root, f"{RUN}:1", 2, "missing run")
    (root / "health.json").write_text(
        '{"perf":{"death":{"p99us":21},"save":{"maxUs":1001},"animDrain":{"n":120,"p99us":65}}}', encoding="ascii")
    result = check(root, expected=0, reason="death p99 21 us")
    if "save max 1001 us" not in result:
        raise ValueError(result)
    if "warning: animDrain" in result:
        raise ValueError(f"animDrain must be exempt from the game-thread p99 warning: {result}")
    print("U3 store check: animDrain p99 65 us exempt, game-thread warnings retained")
    print("condition 6: empty or partial header is an unpublished run, performance excess produces warnings")
    condition6_validation(output)


def stage12a_output(core):
    def rows(store):
        for path in (core / store / "runs").glob("*/*.jsonl"):
            yield from (json.loads(line) for line in path.read_bytes().splitlines())

    detail = list(rows("detail-budget"))
    gaps = [(row["first"], row["last"], row["reason"]) for row in detail if row["k"] == "gap"]
    expected = [(22, 23, "budget"), (24, 24, "oversize"), (25, 25, "queue"),
                (26, 26, "budget"), (27, 27, "oversize"), (28, 28, "oversize")]
    if gaps != expected:
        raise ValueError(f"mixed gap order or save cutoff mismatch: {gaps}")
    if sorted(row["cutoff"] for row in detail if row["k"] == "save") != [27, 29]:
        raise ValueError("mixed-gap save rows did not preserve their captured cutoffs")
    queue = list(rows("detail-queue"))
    if [(row["seq"], row["c"]) for row in queue if row["k"] == "ev"] != [
            (1, "critical"), (2, "detail"), (4, "low")]:
        raise ValueError("detail byte limit accepted incorrect events")
    check(core / "detail-budget/unlimited")

    for name, dropped_kind in (("gap-budget-oversize", "external"), ("gap-queue-oversize", "external"),
                               ("gap-queue-budget", "menu")):
        records = list(rows(name))
        gaps = [row for row in records if row["k"] == "gap"]
        counts = Counter()
        for gap in gaps:
            counts.update(gap["n"])
        if counts != {"level": 3001, dropped_kind: 3001}:
            raise ValueError(f"{name} lost per-kind drop counts: {counts}")
        merged = next((row for row in gaps if row["last"] == 6001), None)
        if merged is None or merged["reason"] != "queue" or set(merged["n"]) != set(counts):
            raise ValueError(f"{name} did not merge the alternating drops up to the cutoff: {merged}")
        if [row["cutoff"] for row in records if row["k"] == "save"] != [6001, 6003]:
            raise ValueError(f"{name} lost a save cutoff")

    timing = [row for row in rows("save-timing") if row["k"] == "save"]
    if len(timing) != 1:
        raise ValueError("contended save row missing")
    save_us, write_us = (timing[0][name] for name in ("saveUs", "writeUs"))
    if not all(math.isfinite(n) and n >= 0 for n in (save_us, write_us)) or save_us - write_us < 20_000:
        raise ValueError(f"save time missed the second mutex wait: save {save_us}, write {write_us}")
    check(core / "save-timing", reason="recorded saveUs max")

    external = list(rows("external"))
    accepted = [(row["seq"], row["d"]) for row in external if row["k"] == "ev" and
                row["t"] == "external" and row["c"] == "critical"]
    if ([seq for seq, _ in accepted] != [1, 2, 4, 5, 6] or not accepted[1][1].get("padding") or
            accepted[2][1].get("text") != "한" * 200 or accepted[3][1].get("text") != "\U0001f600" or
            accepted[4][1]["v"] != 1):
        raise ValueError("external accepted payloads differ from valid inputs")
    gaps = [(row["first"], row["last"], row["reason"], row["n"]) for row in external if row["k"] == "gap"]
    if gaps != [(3, 3, "oversize", {"external": 1})]:
        raise ValueError("external size boundary did not produce one oversize gap")
    health = json.loads((core / "external/health.json").read_bytes())
    if (health["externalRejected"] != {"oversize": 1, "badJson": 11, "badVersion": 6, "badSchema": 5} or
            any(health[key] != 0 for key in ("journalMismatch", "journalDropped", "journalEmpty", "questTextMissing"))):
        raise ValueError(f"incorrect rejection diagnostics: {health['externalRejected']}")
    print("A1 output: bounded alternating gaps, per-kind counts and cutoffs, save timing, external rejection counters")


def external_text_output(core):
    path, = (core / "external-syntax-text/runs").glob("*/*.jsonl")
    data = path.read_bytes()
    if (b"\xe2\x80\xa8" in data or b"\xe2\x80\xa9" in data or
            br'"text":"line\u2028paragraph\u2029end"' not in data):
        raise ValueError("external Unicode separators were not escaped on disk")
    rows = (json.loads(line) for line in data.splitlines())
    texts = [row["d"]["text"] for row in rows if row["k"] == "ev" and row["t"] == "external"]
    if texts != ["line\u2028paragraph\u2029end", "\U0001f600" * 200]:
        raise ValueError("stored Unicode separators or 200 four-byte code points did not decode as submitted")
    print("A1 output: escaped external Unicode separators and four-byte text round-tripped")


def supplement_refs(output):
    stage, objective = dict(event(1), t="quest.stage"), dict(event(2), t="quest.objective")
    gap = {"k": "gap", "first": 3, "last": 4, "n": {"level": 2}, "reason": "budget"}
    journal, instance = dict(event(5), t="quest.journal", ref=1), dict(event(6), t="quest.instance", ref=2)
    root, _ = fixture(output, "valid-refs", [header(), stage, objective, gap, journal, instance,
                                          dict(event(7), ref=5), end(7)])
    check(root, f"{RUN}:7", reason="5 events, 0 gaps, folded: 2")

    for name, row, reason in (
            ("gap-ref", dict(journal, ref=4), "earlier event in this run"),
            ("level-gap-ref", dict(event(5), ref=4), "earlier event in this run"),
            ("future-ref", dict(journal, ref=6), "invalid supplement ref"),
            ("self-ref", dict(event(5), ref=5), "invalid supplement ref"),
            ("boolean-ref", dict(event(5), ref=True), "invalid supplement ref"),
            ("string-ref", dict(event(5), ref="1"), "invalid supplement ref"),
            ("zero-ref", dict(event(5), ref=0), "invalid supplement ref"),
            ("wrong-journal-source", dict(journal, ref=2), "must point to quest.stage"),
            ("wrong-instance-source", dict(instance, seq=5, ref=1), "must point to quest.objective"),
            ("missing-journal-ref", dict(event(5), t="quest.journal"), "invalid supplement ref"),
            ("missing-instance-ref", dict(event(5), t="quest.instance"), "invalid supplement ref")):
        root, _ = fixture(output, name, [header(), stage, objective, gap, row])
        check(root, f"{RUN}:5", expected=1, reason=reason)

    root, _ = fixture(output, "parent-ref", [header(ancestors=[[PARENT, 1]]),
                                           dict(gap, first=1, last=1, n={"level": 1}), dict(journal, seq=2)],
                      [header(PARENT), stage, end(1)])
    check(root, f"{RUN}:2", expected=1, reason="earlier event in this run")


def gap_reason_boundaries(output):
    queue = {"k": "gap", "first": 2, "last": 2, "n": {"level": 1}, "reason": "queue"}
    for name, value in (("null", None), ("number", 1), ("bool", True)):
        root, _ = fixture(output, f"gap-reason-{name}", [header(), event(1), dict(queue, reason=value)])
        check(root, expected=1, reason="invalid gap reason")

    early_budget = dict(queue, first=3, last=4, n={"level": 2}, reason="budget")
    early_oversize = dict(queue, first=5, last=7, n={"external": 3}, reason="oversize")
    late_budget = dict(queue, first=8, last=12, n={"level": 5}, reason="budget")
    late_oversize = dict(queue, first=13, last=18, n={"external": 6}, reason="oversize")
    root, _ = fixture(output, "mixed-gap-reasons", [header(), event(1), queue, early_budget, early_oversize,
                                                   late_budget, late_oversize, end(18)])
    for cutoff, folded, rejected in ((7, 2, 3), (18, 7, 9)):
        result = check(root, f"{RUN}:{cutoff}", expected=2, reason="2..2 (queue)")
        summary = f"story: 1 events, 1 gaps, folded: {folded}, rejected: {rejected}"
        if summary not in result.splitlines():
            raise ValueError(f"unexpected mixed-gap totals at cutoff {cutoff}: {result}")
    print("A1 checker: invalid gap reason types, mixed queue gaps and cutoff-bounded totals")


def stage12a_checker(output):
    save = {"k": "save", "cutoff": 0, "name": "", "at": "2026-01-01T00:00:00.000Z"}
    for version in ("0.1.0", "0.1.1"):
        root, _ = fixture(output, f"legacy-{version}", [dict(header(), plugin=version), save, end(0)])
        check(root, f"{RUN}:0")
    root, _ = fixture(output, "historical-save-max", [
        header(), dict(save, saveUs=1.2, writeUs=0), dict(save, saveUs=1000, writeUs=1),
        dict(save, saveUs=1000.25, writeUs=2), end(0)
    ])
    (root / "health.json").write_text(
        '{"perf":{"save":{"maxUs":0},"quest.instance":{"p99us":100},"stat.baseline":{"p99us":100}}}',
        encoding="ascii")
    result = check(root, reason="recorded saveUs max 1000.25 us > 1000 us")
    if result.count("warning:") != 1:
        raise ValueError(result)
    root, _ = fixture(output, "exact-save-threshold", [header(), dict(save, saveUs=1000, writeUs=0), end(0)])
    if "warning:" in check(root):
        raise ValueError("1000 us is within the save threshold")

    for metric in ("saveUs", "writeUs"):
        for name, value in (("negative", -0.125), ("negative-zero", -0.0), ("number-as-text", "2"),
                            ("bool", True), ("null", None)):
            root, _ = fixture(output, f"{metric}-{name}", [header(), dict(save, **{metric: value})])
            check(root, expected=1, reason=f"invalid save {metric}")
        for name, literal in (("overflow", "1e999"), ("negative-underflow", "-1e-999")):
            root, path = fixture(output, f"{metric}-{name}", [header()])
            data = f'{{"k":"save","cutoff":0,"name":"","at":"","{metric}":{literal}'.encode("ascii")
            with path.open("ab") as stream:
                stream.write(data + f',"crc":"{zlib.crc32(data):08x}"}}\n'.encode("ascii"))
            check(root, expected=1, reason=f"invalid save {metric}")
    supplement_refs(output)
    root, _ = fixture(output, "bad-class", [header(), dict(event(1), c="background")])
    check(root, expected=1, reason="invalid event fields")
    gap = {"k": "gap", "first": 2, "last": 3, "n": {"level": 2}}
    root, _ = fixture(output, "bad-gap-reason", [header(), event(1), dict(gap, reason="other")])
    check(root, expected=1, reason="invalid gap reason")

    for reason in ("queue", "budget", "oversize"):
        suppressed = dict(gap, reason=reason)
        root, _ = fixture(output, reason, [header(), dict(event(1), c="detail"), suppressed,
                                          dict(save, cutoff=3), end(3)])
        check(root, f"{RUN}:2", 1, "splits a gap")
        summary = {"queue": "1 gaps", "budget": "folded: 2", "oversize": "rejected: 2"}[reason]
        check(root, f"{RUN}:3", 2 if reason == "queue" else 0, summary)
        root, _ = fixture(output, f"{reason}-save-cutoff", [header(), event(1), suppressed, dict(save, cutoff=2)])
        check(root, expected=1, reason="gap crosses save cutoff")
    root, _ = fixture(output, "ancestor-folded-rejected",
                      [header(ancestors=[[PARENT, 3]]), dict(event(1), c="detail"),
                       {"k": "gap", "first": 2, "last": 2, "n": {"external": 1}, "reason": "oversize"},
                       dict(save, cutoff=2), end(2)],
                      [header(PARENT), dict(event(1), c="detail"),
                       {"k": "gap", "first": 2, "last": 3, "n": {"level": 2}, "reason": "budget"},
                       dict(save, cutoff=3), end(3)])
    check(root, f"{RUN}:2", 0, "story: 2 events, 0 gaps, folded: 2, rejected: 1")
    print("A1 checker: 0.1.x compatibility, supplement refs, historical save max, signed zero and gap reasons")


def stage12a_report(output):
    rows = [dict(header(), plugin="0.2.0", by="newGame", at="2026-12-08T11:00:00Z")]
    seq = clock = 0

    def add(event_type, advance=100, ref=None, **data):
        nonlocal seq, clock
        seq += 1
        clock += advance
        row = dict(event(seq), t=event_type, ms=clock, d=data)
        if ref is not None:
            row["ref"] = ref
        rows.append(row)
        return seq

    for name in ("Dialogue Menu", "BarterMenu", "ContainerMenu", "Crafting Menu", "Lockpicking Menu",
                 "Sleep/Wait Menu", "Console", "GiftMenu"):
        add("menu", name=name, opening=True)
        add("menu", name=name, opening=False)
    map_seq = add("menu", name="MapMenu", opening=True)
    add("menu", name="MapMenu", opening=False)
    origin = {"key": "Skyrim.esm:1234", "name": "화이트런"}
    target = {"key": "Skyrim.esm:2345", "name": "리버우드"}
    location_seq = add("location", old=origin, new=target)
    add("menu", name="Loading Menu", opening=True)
    travel_seq = add("fastTravel", hours=2.5, **{"from": {"location": origin}})
    add("menu", name="Loading Menu", opening=False)
    cell_seq = add("cell", advance=4900, location=target)
    add("location", advance=1, new={"key": "dyn:1", "name": "시간창 밖 위치"})
    add("menu", name="MapMenu", opening=True)
    add("menu", name="MapMenu", opening=False)
    add("location", old=target, new=origin)

    quest = {"key": "Skyrim.esm:3456", "name": "합성 퀘스트"}
    stage = add("quest.stage", quest=quest, instance=1, stage=10, item=2)
    add("quest.journal", ref=stage, quest=quest, instance=1, stage=10, item=2, text="저널 문장입니다.")
    objective = add("quest.objective", quest=quest, instance=1, index=10, text="<Alias=Guide>와 대화")
    add("quest.instance", ref=objective, quest=quest, instance=1,
        aliases=[{"aliasId": 0, "aliasName": "Guide", "name": "리디아"}],
        globals=[{"key": "Skyrim.esm:4567", "editorId": "TestCount", "value": 3}])
    player = {"key": "player", "name": "플레이어"}
    teammate = {"key": "ref=dyn:1;base=Skyrim.esm:5678", "name": "리디아"}
    for baseline in (True, False):
        add("world.time", baseline=baseline, **({} if baseline else {"deltaHours": 1}))
        add("weather", baseline=baseline, previous="Skyrim.esm:A", weather="Skyrim.esm:B")
        add("player.state", baseline=baseline, what="sneaking", value=not baseline)
        for actor in (player, teammate):
            add("equip.snapshot", baseline=baseline, actor=actor)
    add("external", v=1, kind="custom", occurrenceId="synthetic-report",
        rating="general", certainty="fact", source="verify")
    for kind in ("discovered", "cleared", "level", "soul", "skill", "craft"):
        add(kind)
    save = {"k": "save", "cutoff": seq, "name": "합성 저장", "at": rows[0]["at"]}
    rows.extend([dict(save, saveUs=500, writeUs=2), dict(save, saveUs=1000, writeUs=4)])
    for reason, counts in (("queue", {"menu": 1}), ("budget", {"cell": 2}), ("oversize", {"external": 1})):
        first = seq + 1
        seq += sum(counts.values())
        rows.append({"k": "gap", "first": first, "last": seq, "reason": reason, "n": counts})
    rows.append(end(seq))

    def report(store, *options, expected=0, status="OK"):
        result = command([sys.executable, REPORT, store, *options], expected, quiet=True)
        if not result.splitlines()[0].startswith(f"저장소 {status} — "):
            raise ValueError(result)
        return result

    labels = ("A3-① 저장", "A3-② 메뉴", "A3-③ 빠른 이동", "A3-④ 퀘스트", "A3-⑤ 장면", "A3-⑥ 외부 사건", "A4")

    def summary(result, statuses):
        expected = ["항목 | 결과", *(f"{label} | {status}" for label, status in zip(labels, statuses))]
        if result.splitlines()[-len(expected):] != expected:
            raise ValueError(result)

    old = [header(PARENT), event(1), end(1)]
    root, _ = fixture(output, "report-pass", rows, old)
    health = {"perf": {"menu": {"n": 22, "p99us": 20}}, "journalMismatch": 1, "journalEmpty": 0,
              "questTextMissing": 0, "journalDropped": 0, "externalRejected": {"badJson": 1}}
    (root / "health.json").write_text(json.dumps(health), encoding="utf-8")
    result = report(root, "--since", "2026-12-08T20:00:00+09:00", "--runs", RUN, PARENT)
    summary(result, ["통과"] * len(labels))
    fragments = [
        "저장소 OK — 전체 실행 2건", "aaaaaaaa 2026-12-08T11:00:00Z by=newGame cosave=none",
        "saveUs 최대 1000 µs · 중앙값 750 µs", "writeUs 최대 4 µs · 중앙값 3 µs",
        "MapMenu 열림 2회 · 닫힘 2회", "미관측 목록 — 없음", "menu p99 20 µs (마지막 프로세스",
        'fastTravel hours=2.5 from={"location": {"key": "Skyrim.esm:1234", "name": "화이트런"}}',
        "낡은 출발지 없음", '일치 · "저널 문장입니다."', '"aliasName": "Guide", "name": "리디아"',
        '"editorId": "TestCount", "value": 3', "journalMismatch=1 · journalEmpty=0",
        "world.time 변화 1건 · deltaHours=[1]", '"Skyrim.esm:A" → "Skyrim.esm:B"',
        "sneaking 1건", "플레이어 재스냅숏 1건", '"리디아" (ref=dyn:1;base=Skyrim.esm:5678) 1건',
        'external 1건 · kind별 custom 1건', 'externalRejected — {"badJson": 1}', "newGame·coc 실행 1건",
        "level 1건", "queue gap 1줄 · 누락 사건 1건", "budget gap 1줄 · 누락 사건 2건",
        "oversize gap 1줄 · 누락 사건 1건", "gap kind별 합계 — menu 1건, cell 2건, external 1건",
    ]
    if any(fragment not in result for fragment in fragments) or "cccccccc" in result:
        raise ValueError(result)
    travel = result.split("\nA3-③ 빠른 이동\n")[1].split("\nA3-④ 퀘스트\n")[0]
    positions = [travel.index(f"    seq={item} ") for item in (map_seq, location_seq, travel_seq, cell_seq)]
    if positions != sorted(positions) or "시간창 밖 위치" in travel:
        raise ValueError(travel)
    unfiltered = report(root)
    summary(unfiltered, ["통과"] * len(labels))
    if "cccccccc" in unfiltered or "level 2건" in unfiltered:
        raise ValueError(unfiltered)

    empty, _ = fixture(output, "report-empty", [dict(header(), plugin="0.10.0"), end(0)])
    (empty / "health.json").write_text('{"journalMismatch":0}', encoding="utf-8")
    result = report(empty)
    # The empty run still starts by coc, which alone satisfies A4.
    summary(result, ["미관측"] * (len(labels) - 1) + ["통과"])
    if ("aaaaaaaa 2026-01-01T00:00:00.000Z by=coc" not in result
            or "검토 반영 전 빌드의 health.json" not in result):
        raise ValueError(result)
    if "선택된 실행 없음" not in report(empty, "--since", "2026-01-01T00:00:00.001Z"):
        raise ValueError("report included an execution earlier than --since")
    if "선택된 실행 없음" not in report(root, "--runs", PARENT):
        raise ValueError("report included an execution outside the eligible IDs")

    broken, path = fixture(output, "report-damage", rows)
    path.write_bytes(path.read_bytes().replace(b'"hours":2.5', b'"hours":2.6'))
    result = report(broken, expected=1, status="손상")
    if ("CRC mismatch" not in result.splitlines()[0] or "external 1건" not in result
            or "fastTravel 0건" not in result or "A3-⑤ 장면 | 통과" not in result):
        raise ValueError(result)

    anomalies = []
    for row in rows:
        if row.get("t") == "fastTravel":
            row = dict(row, d={"hours": 2.5})
        if row.get("t") == "quest.journal":
            row = dict(row, d=dict(row["d"], item=3))
        if row["k"] == "save":
            row = dict(row, saveUs=1001)
        anomalies.append(row)
    root, _ = fixture(output, "report-anomalies", anomalies)
    (root / "health.json").write_text('{"perf":{"menu":{"p99us":21}}}', encoding="utf-8")
    result = report(root)
    summary(result, ["이상", "이상", "이상", "이상", "통과", "통과", "통과"])
    print("A3·A4 report: 통과, 미관측, 이상, CRC 손상 뒤 복구, 버전·시각·runId 필터 확인")


def stage12a_autotest(output):
    rows = [dict(header(), plugin="0.2.0", by="load", at="2026-01-01T00:00:04Z")]
    sword = {"key": "Skyrim.esm:12EB7"}
    player = {"key": "player"}
    quest = {"key": "TulliusNovelistTest.esp:802"}
    whiterun = {"key": "Skyrim.esm:18A56"}
    riverwood = {"key": "Skyrim.esm:13163"}
    town = {"key": "Skyrim.esm:300"}
    world = {"key": "Skyrim.esm:3C"}
    overcast, clear, storm = "Skyrim.esm:ABC", "Skyrim.esm:81A", "Skyrim.esm:C8220"

    def add(at, kind, ref=None, **data):
        seq = len(rows)
        row = dict(event(seq), ms=at * 1000, t=kind, d=data)
        if ref is not None:
            row["ref"] = ref
        rows.append(row)
        return seq

    add(5, "baseline", name="테스트 영웅", location=riverwood)
    add(5, "world.time", baseline=True)
    add(5, "weather", baseline=True, weather=overcast)
    add(5, "player.state", baseline=True, what="sneaking", value=False)
    add(5, "equip.snapshot", baseline=True, actor=player, rightHand=sword)
    for at, menu in enumerate(("Console", "MapMenu", "ContainerMenu", "Lockpicking Menu"), 12):
        add(at, "menu", name=menu, opening=True)
        add(at + 0.5, "menu", name=menu, opening=False)
    add(17, "world.time", deltaHours=2)
    add(18, "weather", previous=overcast, weather=clear)
    add(20, "weather", previous=clear, weather=storm)
    add(22, "player.state", what="godMode", value=True)
    add(24, "player.state", what="godMode", value=False)
    add(26, "player.state", what="sneaking", value=True)
    released = add(28, "equip.snapshot", actor=player, rightHand=None)
    add(31, "equip.snapshot", actor=player, rightHand=sword)
    other_stage = add(35, "quest.stage", quest={"key": "Skyrim.esm:333"}, stage=10)
    stage = add(35, "quest.stage", quest=quest, stage=10)
    journal = add(35.1, "quest.journal", ref=stage, quest=quest, text="TN autotest journal for 테스트 영웅.")
    objective = add(35.2, "quest.objective", quest=quest, index=10)
    add(35.3, "quest.instance", ref=objective, quest=quest, aliases=[{"aliasName": "Hero", "name": "테스트 영웅"}])
    add(39, "external", occurrenceId="tn-test-123-ok", text="시험 사건")
    case = add(39.1, "external", occurrenceId="tn-test-123-case")
    first_loading = add(45, "menu", name="Loading Menu", opening=True)
    first = add(47, "fastTravel", hours=2.5)
    first_location = add(47.2, "location", new=whiterun, cell=town, worldspace=world)
    add(48, "menu", name="Loading Menu", opening=False)
    first_cell = add(49, "cell", location=whiterun, cell=town, worldspace=world)
    add(52.5, "menu", name="Loading Menu", opening=True)
    add(53, "fastTravel", hours=2.5, **{"from": {"location": whiterun, "cell": town, "worldspace": world}})
    riverwood_cell = {"key": "Skyrim.esm:400"}
    add(53.2, "location", new=riverwood, cell=riverwood_cell, worldspace=world)
    add(54, "menu", name="Loading Menu", opening=False)
    add(55, "cell", location=riverwood, cell=riverwood_cell, worldspace=world)
    rows.extend((
        {"k": "gap", "reason": "oversize", "first": len(rows), "last": len(rows), "n": {"external": 1}},
        {"k": "save", "name": "TN_output", "saveUs": 1000, "cutoff": len(rows), "at": "2026-01-01T00:01:01Z"},
    ))

    def utc(seconds):
        minute, second = divmod(seconds, 60)
        return f"2026-01-01T00:{int(minute):02d}:{second:06.3f}Z"

    def line(at, step, status, **fields):
        return "\t".join((utc(at), "123", RUN, step, status, *(f"{key}={value}" for key, value in fields.items()))) + "\n"

    waits = {
        "main": line(1.2, "main", "wait", main_menu="false", loading="true", message_box="false",
                     busy="true", modal="false", fader="true"),
        "G2": line(15.2, "G2", "wait", menu="ContainerMenu", close_attempt=1),
        "G6a": line(51.5, "G6a", "wait", replied="true", ready="false",
                    worldspace=world["key"], marker_distance=2800),
    }
    log = line(1, "marker", "ok", mode="game", save="TN_autotest_base", out_save="TN_output")
    for step, start, end_at, fields in (
        ("main", 1, 3, {}), ("load", 3, 6, {}), ("G0", 6, 7, {}), ("G1", 7, 12, {}),
        ("G2", 12, 17, {"console_opened": utc(13), "console_closed": utc(13.5)}),
        ("G3", 17, 35, {"weather_start": overcast, "weather_a": clear, "weather_b": storm,
                       "sneaking_before": "false", "released_hand": "null"}),
        ("G4", 35, 38, {}), ("G5", 38, 41, {}),
        ("G6a", 41, 52, {"destination": "Whiterun", "map_closed": utc(43), "loading_open": utc(46),
                           "arrived": utc(51), "location": whiterun["key"], "cell": town["key"], "worldspace": world["key"]}),
        ("G6b", 52, 58, {"destination": "Riverwood", "map_closed": utc(53), "loading_open": utc(53.5),
                           "arrived": utc(57), "location": riverwood["key"], "cell": riverwood_cell["key"],
                           "worldspace": world["key"]}),
        ("G7", 58, 63, {"out_save": "TN_output"}), ("G8", 63, 66, {}),
    ):
        log += line(start, step, "start") + waits.get(step, "") + line(end_at, step, "ok", **fields)
    log += line(66, "quit", "ok")

    def report(name, records, expected, reason, *, other=None, health_at=65, stage_log=log, mode="game"):
        root, _ = fixture(output, f"autotest-{name}", records, other)
        (root / "steps.log").write_text(stage_log, encoding="utf-8")
        for suffix in ("ess", "skse"):
            slot = "TN_autotest_base" if mode == "prepare" else "TN_output"
            (root / f"{slot}.{suffix}").touch()
        health = root / "health.json"
        health.write_text(json.dumps({"externalRejected": {"oversize": 1, "badJson": 2,
                                                            "badVersion": 2, "badSchema": 2}}), encoding="utf-8")
        modified = datetime.fromisoformat(utc(0)).timestamp() + health_at
        os.utime(health, (modified, modified))
        return command([sys.executable, REPORT, root, "--autotest", root / "steps.log", "--mode", mode,
                        "--process-start", utc(0), "--process-end", utc(70), "--saves", root,
                        "--pid", "123", "--run-id", RUN], expected, reason, quiet=True)

    report("pass", rows, 0, "이상 0 · 판정 불가 0")
    missing_case = [dict(row, d={"occurrenceId": "other-normal"}) if i == case else row for i, row in enumerate(rows)]
    prior = [dict(header(PARENT), plugin="0.2.0", at="2025-12-31T23:00:00Z"), dict(rows[case], seq=1)]
    report("other-run", missing_case, 1, "G5 외부 사건 | 이상", other=prior)
    overlap = [dict(prior[0], at=utc(10)), prior[1]]
    report("overlap", rows, 1, "프로세스 실행 수 | 이상", other=overlap)
    report("game-previous-run", [dict(rows[0], at=utc(2)), *rows[1:]], 1, "기록기 실행 머리 시각이 load 구간 밖")
    report("stale-health", rows, 1, "G5 거부 카운터 | 판정 불가", health_at=-1)
    report("wrong-slot", [*rows[:-1], dict(rows[-1], name="different")], 1, "지정 슬롯 저장 | 이상")
    unarmed = "Skyrim.esm:1F4"
    unarmed_rows = [dict(row, d=dict(row["d"], rightHand={"key": unarmed})) if i == released else row
                    for i, row in enumerate(rows)]
    unarmed_log = log.replace("released_hand=null", f"released_hand={unarmed}")
    report("unarmed-weapon", unarmed_rows, 0, "G3 장비 | 통과", stage_log=unarmed_log)
    report("different-release", unarmed_rows, 1, "G3 장비 | 이상")
    other_weapon = "Skyrim.esm:13790"
    armed_rows = [dict(row, d=dict(row["d"], rightHand={"key": other_weapon})) if i == released else row
                  for i, row in enumerate(rows)]
    report("other-weapon", armed_rows, 1, "G3 장비 | 이상",
           stage_log=log.replace("released_hand=null", f"released_hand={other_weapon}"))
    # AE 1.6.1170 sends the arrival location before TESFastTravelEndEvent (game AutoTest 2026-12-08).
    reversed_travel = [dict(row, t=rows[first_location]["t"], d=rows[first_location]["d"]) if i == first
                       else dict(row, t=rows[first]["t"], d=rows[first]["d"]) if i == first_location else row
                       for i, row in enumerate(rows)]
    report("location-first-travel", reversed_travel, 0, "G6a 도착 | 통과")
    wrong_arrival = [dict(row, d=dict(row["d"], new=riverwood)) if i == first_location else row
                     for i, row in enumerate(rows)]
    report("wrong-arrival", wrong_arrival, 1, "G6a 도착 | 이상")
    before_loading = [*rows[:first_loading], dict(rows[first_location], seq=first_loading, ms=44000),
                      *(dict(row, seq=row["seq"] + 1) for row in rows[first_loading:first_location]),
                      *rows[first_location + 1:]]
    report("location-before-loading", before_loading, 1, "G6a 도착 | 이상")
    wrong_worldspace = [dict(row, d=dict(row["d"], worldspace={"key": "Skyrim.esm:1A26F"})) if i == first_cell else row
                        for i, row in enumerate(rows)]
    report("wrong-cell-worldspace", wrong_worldspace, 1, "G6a 도착 | 이상")
    wrong_ref = [dict(row, ref=other_stage) if i == journal else row for i, row in enumerate(rows)]
    report("wrong-ref", wrong_ref, 1, "G4 퀘스트 저널 | 이상")
    report("no-save", rows[:-1], 1, "지정 슬롯 저장 | 이상")
    report("wrong-case", missing_case, 1, "G5 외부 사건 | 이상")
    slow_loading = log.replace(f"loading_open={utc(53.5)}", f"loading_open={utc(54.5)}")
    report("slow-loading", rows, 1, "G6b 지도 출발지 | 판정 불가", stage_log=slow_loading)

    def short_log(mode, out_save, steps):
        script_log = line(1, "marker", "ok", mode=mode, out_save=out_save)
        for index, (step, fields) in enumerate(steps, 1):
            script_log += line(index * 5, step, "start") + line(index * 5 + 4, step, "ok", **fields)
        return script_log + line(66, "quit", "ok")

    base = "TN_autotest_base"
    prepare = short_log("prepare", base, (("main", {}), ("load", {}),
                        ("P1", {"destination": "Riverwood", "location": riverwood["key"]}), ("P2", {"out_save": base})))
    prepare_rows = [dict(rows[0], at=utc(11)), dict(rows[1], d={"location": whiterun}),
                    dict(rows[first_location], seq=2, d={"new": riverwood})]
    report("prepare", prepare_rows, 0, "prepare 기준 세이브 | 통과", stage_log=prepare, mode="prepare")
    report("prepare-previous-run", [dict(prepare_rows[0], at=utc(9)), *prepare_rows[1:]], 1,
           "기록기 실행 머리 시각이 load 구간 밖", stage_log=prepare, mode="prepare")
    smoke = {"key": "Skyrim.esm:32AE7"}
    coc = short_log("coc", "", (("main", {}), ("C1", {"cell": smoke["key"]}), ("C2", {})))
    coc_rows = [dict(rows[0], by="coc", at=utc(11)), dict(rows[1], d={"cell": smoke})]
    report("coc", coc_rows, 0, "coc QASmoke | 통과", stage_log=coc, mode="coc")
    report("coc-previous-run", [dict(coc_rows[0], at=utc(9)), *coc_rows[1:]], 1,
           "기록기 실행 머리 시각이 C1 구간 밖", stage_log=coc, mode="coc")
    report("coc-later-run", [dict(coc_rows[0], at=utc(24.001)), *coc_rows[1:]], 1,
           "기록기 실행 머리 시각이 C1 구간 밖", stage_log=coc, mode="coc")
    print("자동 시험 판정: 세 모드 정상, 합성 반례 17건 확인")


def menu_trace_output(root):
    root.mkdir()
    tool = REPO / "tools/menu_trace.py"
    trace = root / "synthetic.jsonl"
    stages = root / "stages.log"
    header = dict(type="header", pid=123, startedUtc="2026-01-01T00:00:00.250000Z",
                  startedSteadyNs=746000, tscHz=2_000_000_000, capacity=16384, dropped=0)
    defaults = dict(t=400.0, tid=42, cpu0=2, cpu1=2, menu="HUD Menu", opening=True, tracked=False,
                    active=False, emitted=False, wallNs=1001, outerNs=1500, cycles=4000,
                    lookupNs=0, observeNs=0, stateNs=0, placeNs=0, emitNs=0, baselineNs=0,
                    woke=False, contended=False, lockStages=[])
    sub = dict(entityNs=18000, entityCount=3, keyFileNs=6000, keyFormatNs=1500, nameNs=7000,
               copyCount=6, copyNs=12000, emitBodyNs=800, gameDaysNs=200, recordPreNs=300,
               recordLockNs=400, recordLockedNs=2200, notifyNs=1700, recordPostNs=500)
    slower_sub = dict(sub, entityNs=21000, copyCount=7, recordLockNs=800)
    close_sub = dict(sub, entityNs=0, entityCount=0, keyFileNs=0, keyFormatNs=0, nameNs=0, copyCount=0, copyNs=0)
    rows = [dict(defaults, seq=i, opening=i % 2 != 0) for i in range(1, 130)]
    rows.extend([
        dict(defaults, seq=130, t=750.5, menu="MapMenu", tracked=True, active=True,
             emitted=True, wallNs=46500, outerNs=48000, cycles=24000, cpu1=3, sub=slower_sub,
             lookupNs=100, observeNs=200, stateNs=300, placeNs=400, emitNs=38000, baselineNs=500),
        dict(defaults, seq=131, t=760.0, menu="MapMenu", opening=False, tracked=True, active=True,
             emitted=True, wallNs=33001, outerNs=34700, cycles=50000, observeNs=24000, emitNs=6500,
             contended=True, lockStages=["observe"], sub=close_sub),
        dict(defaults, seq=132, t=2000.0, menu="MapMenu", tracked=True, active=True, emitted=True,
             wallNs=30001, outerNs=62000, cycles=64000, placeNs=21000, emitNs=6500, woke=True, sub=sub),
        dict(defaults, seq=133, timed=False, wallNs=1001, sub=sub),
        dict(defaults, seq=134, wallNs=0),
    ])
    trace.write_text("".join(json.dumps(row) + "\n" for row in (header, *rows)), encoding="utf-8")
    stages.write_text(
        f"2026-01-01T00:00:01.000500Z\t123\t{RUN}\tG2\tstart\n"
        f"2026-01-01T00:00:01.001000Z\t456\t{PARENT}\tOTHER\tstart\n"
        f"2026-01-01T00:00:01.002000Z\t123\t{RUN}\tG2.wait\tskip\n"
        f"2026-01-01T00:00:01.100000Z\t123\t{RUN}\tG2\tok\n"
        f"2026-01-01T00:00:02.000000Z\t123\t{RUN}\tG6b\tstart\n"
        f"2026-01-01T00:00:03.000000Z\t123\t{RUN}\tquit\tok\n",
        encoding="utf-8")

    argv = [sys.executable, tool, trace, "--stage-log", stages]
    report = json.loads(command([*argv, "--json"], quiet=True))
    if report["overall"] != dict(n=132, p50us=2, p95us=2, p99us=34, maxUs=46.5):
        raise ValueError(f"menu trace percentile mismatch: {report['overall']}")
    menus = {(row["menu"], row["opening"]): (row["n"], row["p99us"]) for row in report["menus"]}
    if menus != {("HUD Menu", True): (65, 1.001), ("HUD Menu", False): (64, 1.001),
                 ("MapMenu", True): (2, 46.5), ("MapMenu", False): (1, 33.001)}:
        raise ValueError(f"menu trace grouping mismatch: {menus}")
    slow = report["slowest"]
    detail = [(row["seq"], row["classification"], row["stage"], row["residualNs"], row["timingPreemptedLowerBoundNs"],
               row["cpuChanged"], row["woke"], row["contended"]) for row in report["over20us"]]
    if len(slow) != 10 or detail != [(130, "preempted", "G2", 36000.0, 34500.0, True, False, False),
                                      (131, "lock", "G2", 9700.0, 8001.0, False, False, True),
                                      (132, "place", "G6b", 30000.0, 0, False, True, False)]:
        raise ValueError(f"menu trace attribution mismatch: {detail}")
    other_times = [(row["otherNs"], row.get("emitOtherNs")) for row in slow[:4]]
    if other_times != [(7000, 31500), (2501, 400), (2501, 400), (1001, None)]:
        raise ValueError(f"menu trace unmeasured time mismatch: {other_times}")
    expected_subs = {
        ("MapMenu", True): dict(n=2, means=dict(sub, entityNs=19500, copyCount=6.5, recordLockNs=600)),
        ("MapMenu", False): dict(n=1, means=close_sub),
    }
    summaries = {(row["menu"], row["opening"]): row["sub"] for row in report["menus"] if "sub" in row}
    if summaries != expected_subs or [row.get("sub") for row in slow[:4]] != [slower_sub, close_sub, sub, None]:
        raise ValueError(f"menu trace substage mismatch: {summaries}")
    table = command([*argv, "--top", "1"], quiet=True)
    if not all(value in table for value in ("p99 us", "34.000", "Slowest 1 calls", "preempted",
                                            "stage=G2", "Calls over 20 us (3)", "stage=G6b  place",
                                            "Substage averages", "19.500", "6.500",
                                            "sub entityNs=21000 entityCount=3", "recordPostNs=500",
                                            "otherNs=7000", "emitOtherNs=31500", "residual=36000.0 ns",
                                            "Timing preemption lower bound=34500.0 ns")):
        raise ValueError(f"menu trace table mismatch:\n{table}")

    second = root / "second.jsonl"
    extra = [dict(defaults, seq=1, menu="MapMenu", wallNs=1_131_001, cycles=None),
             dict(defaults, seq=2, wallNs=4_500_000, cycles=None),
             dict(defaults, seq=3, menu=None, address="0x1000", timed=True, wallNs=0),
             dict(defaults, seq=4, menu=None, address="0x2000")]
    second.write_text("".join(json.dumps(row) + "\n" for row in ({**header, "pid": 789}, *extra)), encoding="utf-8")
    combined = json.loads(command([*argv, second, "--top", "0", "--json"], quiet=True))
    if combined["overall"] != dict(n=136, p50us=2, p95us=2, p99us=2048, maxUs=4500) or combined["slowest"]:
        raise ValueError(f"combined menu trace percentile mismatch: {combined['overall']}")
    runs = [(row["pid"], row["n"], row["p99us"]) for row in combined["traces"]]
    if runs != [(123, 132, 34), (789, 4, 4500)]:
        raise ValueError(f"per-process menu trace percentile mismatch: {runs}")
    unknown = {row["address"]: (row["n"], row["p99us"]) for row in combined["menus"] if row["menu"] is None}
    if unknown != {"0x1000": (1, 0), "0x2000": (1, 1.001)}:
        raise ValueError(f"menu trace address grouping mismatch: {unknown}")
    combined_table = command([*argv, second, "--top", "0"], quiet=True)
    if not all(value in combined_table for value in ("0x1000", "0x2000", "n=132, p99=34.000 us", "n=4, p99=4500.000 us")):
        raise ValueError(f"combined menu trace table mismatch:\n{combined_table}")
    combined_map = next(row for row in combined["menus"] if row["menu"] == "MapMenu" and row["opening"])
    if combined_map["n"] != 3 or combined_map["sub"] != expected_subs["MapMenu", True]:
        raise ValueError(f"old menu trace row affected substage averages: {combined_map}")
    print("menu trace analyzer: percentiles, phases, substages, stage matching, and both output formats OK")


def trace_report_output(root):
    root.mkdir()
    argv = [sys.executable, "-X", "utf8", REPO / "tools/trace_report.py"]
    header = dict(type="header", schema=1, mode="recorder", runtime="1.6.1170.0", qpcHz=1000, tscHz=1_000_000_000,
                  pid=123, startedUtc="2026-01-01T00:00:00Z", startedQpc=90, frameHook=dict(status="installed"),
                  metrics=["poll", "cell", "death", "skill", "save", "writeRecord", "menu"])

    def write(name, rows, **fields):
        path = root / f"{name}.jsonl"
        path.write_text("".join(json.dumps(row) + "\n" for row in ({**header, **fields}, *rows)), encoding="utf-8")
        return path

    def frame(qpc, number):
        return dict(type="frame", tid=1, qpc=qpc, frame=number)

    def call(metric, qpc, ns, *, excluded=0, depth=0, tid=1, cycles=None):
        return dict(type="call", metric=metric, tid=tid, qpc=qpc, durNs=ns, excludedNs=excluded,
                    depth=depth, cycles=cycles, cpu0=0, cpu1=0)

    def status(qpc, dropped=0, frames=0, *, written=0, pending=0):
        return dict(type="status", qpc=qpc, dropSampleStartQpc=qpc - 1, dropped=dropped, droppedFrames=frames,
                    written=written, pending=pending)

    def summarize(path, *options):
        return json.loads(command([*argv, path, *options, "--json"], quiet=True))

    def compare(base, measured, *options):
        return json.loads(command([*argv, "--compare", base, measured, *options, "--json"], quiet=True))

    rows = [
        frame(100, 1), call("skill", 116, 50_000, tid=2),
        call("poll", 100, 100_000, excluded=40_000, cycles=50_000),
        call("cell", 101, 60_000, depth=1, excluded=40_000),
        call("death", 104, 10_000), call("skill", 99, 20_000, tid=2),
        frame(116, 2), call("skill", 115, 20_000, tid=2), call("skill", 134, 20_000, tid=2),
        frame(134, 3), call("skill", 135, 20_000, tid=2),
        status(134, written=9), status(140, written=11, pending=1),
    ]
    recorder = write("recorder", rows)
    baseline_rows = [frame(100, 1), frame(115, 2), frame(130, 3), status(140)]
    baseline = write("baseline", baseline_rows, mode="framesOnly", metrics=[])
    empty = write("empty", [])
    one_frame_marker = write("one-marker", [frame(100, 1)])
    rank = write("rank", [call("rank", 10, ns, cycles=ns) for ns in range(1, 101)])

    report = summarize(recorder)
    expected_frames = dict(n=2, meanNs=17_000_000, p50Ns=16_000_000, p99Ns=18_000_000, maxNs=18_000_000)
    expected_totals = dict(n=2, p50Ns=50_000, p99Ns=90_000, maxNs=90_000)
    if report["frames"] != expected_frames or report["recorderPerFrame"] != expected_totals or report["outsideCalls"] != 3:
        raise ValueError(f"trace frame assignment or nested/excluded total mismatch: {report}")
    poll = report["metrics"]["poll"]
    if (poll["recorder"]["maxNs"], poll["excluded"]["maxNs"], poll["preempted"], poll["steady"]) != (60_000, 40_000, 1, None):
        raise ValueError(f"trace metric split or preemption mismatch: {poll}")
    death = report["metrics"]["death"]
    if death["steady"] != death["recorder"] or death["preempted"] or death["noCycles"] != 1:
        raise ValueError(f"trace steady figure should keep calls without preemption evidence: {death}")
    if report["status"] != rows[-1] or report["metrics"]["save"]["recorder"] is not None:
        raise ValueError(f"trace last status or unsampled metric mismatch: {report}")
    report = summarize(rank)
    if report["metrics"]["rank"]["recorder"] != dict(n=100, p50Ns=50, p99Ns=99, maxNs=100):
        raise ValueError(f"trace percentile rank mismatch: {report}")
    damage_metrics = ["damage", "damage.skip"]
    damage_calls = [call("damage", 103, 23_000), call("damage", 104, 19_000),
                    call("damage.skip", 105, 2_000), call("damage.skip", 106, 1_000)]
    damage_trace = write("damage-paths", [frame(100, 1), *damage_calls, frame(116, 2), status(117)],
                         metrics=damage_metrics)
    damage_report = summarize(damage_trace)
    paths = damage_report["metrics"]
    if list(paths) != damage_metrics:
        raise ValueError(f"damage trace paths must be grouped separately: {paths}")
    for metric, p99 in (("damage", 23_000), ("damage.skip", 2_000)):
        if paths[metric]["n"] != 2 or paths[metric]["recorder"]["p99Ns"] != p99:
            raise ValueError(f"wrong {metric} sample count or p99: {paths[metric]}")
    if damage_report["recorderPerFrame"]["p99Ns"] != 45_000:
        raise ValueError(f"damage paths did not contribute exactly once: {damage_report}")
    no_skip = write("damage-no-skip", damage_calls[:2], metrics=damage_metrics)
    if "damage.skip n=0 판정 불가" not in command([*argv, no_skip], quiet=True):
        raise ValueError("trace report omitted the zero-sample damage.skip metric")
    print("U1 B trace report: damage n=2 p99=23 us, damage.skip n=2 p99=2 us, frame total=45 us, zero samples shown")
    for path, reason in ((empty, "프레임 표식 없음"), (one_frame_marker, "프레임 표식 1개")):
        output = command([*argv, path], quiet=True)
        if not all(value in output for value in ("save n=0 판정 불가", "프레임 시간 판정 불가", reason, "writeRecord")):
            raise ValueError(f"trace missing-sample verdict mismatch: {output}")

    diff = compare(baseline, recorder)["comparison"]
    if not math.isclose(diff["meanDifferencePct"], 100 * 2 / 15) or diff["p99DifferenceMs"] != 3:
        raise ValueError(f"trace comparison mismatch: {diff}")
    output = command([*argv, "--compare", baseline, empty], quiet=True)
    if "비교 판정 불가 (recorder: 프레임 표식 없음)" not in output:
        raise ValueError(f"trace missing comparison verdict mismatch: {output}")

    gap = write("frame-gap", [
        frame(100, 1), call("skill", 100, 600_000), frame(116, 2),
        call("skill", 116, 600_000), call("skill", 132, 600_000), frame(148, 4),
        call("save", 148, 500_000), call("writeRecord", 149, 200_000, depth=1),
        frame(164, 5), status(170, dropped=1, frames=1),
    ])
    report = summarize(gap)
    expected_frames = dict(n=2, meanNs=16_000_000, p50Ns=16_000_000, p99Ns=16_000_000, maxNs=16_000_000)
    expected_totals = dict(n=2, p50Ns=500_000, p99Ns=600_000, maxNs=600_000)
    if (report["frames"], report["recorderPerFrame"], report["skippedFrameIntervals"], report["skippedFrameCalls"],
            report["outsideCalls"], report["callDrops"]) != (expected_frames, expected_totals, 1, 2, 0, 0):
        raise ValueError(f"trace merged a frame gap or counted writeRecord twice: {report}")
    if report["metrics"]["writeRecord"]["recorder"]["maxNs"] != 200_000:
        raise ValueError(f"writeRecord metric missing: {report}")

    anim = write("anim-worker", [
        call("animDrain", 95, 150_000, tid=2), call("skill", 96, 5_000),
        frame(100, 1), call("poll", 101, 25_000), call("animPoll", 102, 8_000, depth=1),
        call("animDrain", 105, 150_000, tid=2), frame(116, 2),
        call("animDrain", 130, 150_000, tid=2), call("skill", 132, 5_000), frame(148, 4),
        call("animDrain", 149, 150_000, tid=2), status(150),
    ])
    report = summarize(anim)
    drain = report["metrics"]["animDrain"]["recorder"]
    if (drain["n"], drain["maxNs"], report["recorderPerFrame"]["maxNs"]) != (4, 150_000, 25_000):
        raise ValueError(f"animDrain must be measured separately from the frame total: {report}")
    if (report["skippedFrameIntervals"], report["skippedFrameCalls"], report["outsideCalls"]) != (1, 1, 1):
        raise ValueError(f"animDrain must be excluded from skipped-frame and outside-frame calls: {report}")
    print("U3 trace report: four animDrain calls measured separately, frame total 25 us, one game-thread call in each counter")

    lost = write("call-loss", [*rows, status(150, dropped=2, written=11)])
    report = summarize(lost)
    if report["callDrops"] != 2 or report["recorderPerFrame"] is not None or report["recorderFrameReason"] != "호출 유실 2":
        raise ValueError(f"trace call loss did not invalidate per-frame costs: {report}")
    for paths in ([lost], ["--compare", baseline, lost]):
        output = command([*argv, *paths], quiet=True)
        if "판정 불가(호출 유실 2)" not in output:
            raise ValueError(f"trace call loss did not invalidate verdict: {output}")
    if compare(baseline, lost)["comparison"] != dict(reason="호출 유실 2"):
        raise ValueError("trace call loss still emitted numeric comparison")

    windowed_loss = write("windowed-loss", [*rows[:-2], status(92), status(96, dropped=2), status(105, dropped=2),
                                           status(110, dropped=3), status(140, dropped=3)])
    for first, last, expected in ((100, 120, (1, "window")), (116, 134, (0, "window")),
                                  (106, 134, (3, "file")), (116, 150, (None, None))):
        report = summarize(windowed_loss, "--window", str(first), str(last))
        if (report["callDrops"], report["callDropScope"]) != expected:
            raise ValueError(f"trace call loss attribution mismatch for [{first}, {last}): {report}")
        if bool(report["recorderPerFrame"]) != (expected[0] == 0):
            raise ValueError(f"trace window loss verdict mismatch: {report}")

    right_edge = write("right-edge-loss", [*rows[:-2], status(117), status(125, dropped=2)])
    report = summarize(right_edge, "--window", "100", "120")
    if (report["callDrops"], report["callDropScope"], report["recorderPerFrame"]) != (2, "file", None):
        raise ValueError(f"trace right edge call loss attribution mismatch: {report}")
    output = command([*argv, right_edge, "--window", "100", "120"], quiet=True)
    if "호출 유실 2개 (파일 전체 기준)" not in output:
        raise ValueError(f"trace file-wide loss omitted its scope: {output}")

    no_status = write("no-status", rows[:-2])
    uncovered = write("uncovered", rows[:-1])
    old_status = status(150)
    del old_status["dropSampleStartQpc"]
    legacy = write("legacy-status", [*rows[:-2], old_status])
    unknown = "유실 확인 불가: 구간 끝 뒤 상태 줄 없음"
    for path in (uncovered, no_status, legacy):
        report = summarize(path, "--window", "100", "134")
        if (report["callDrops"], report["recorderPerFrame"], report["recorderFrameReason"]) != (None, None, unknown):
            raise ValueError(f"trace lacks end-of-window loss evidence: {report}")
        output = command([*argv, path, "--window", "100", "134"], quiet=True)
        if not all(value in output for value in ("호출 유실 모름", f"프레임당 기록기 합계 판정 불가({unknown})")):
            raise ValueError(f"trace unknown loss verdict mismatch: {output}")
    if compare(baseline, no_status, "--recorder-window", "100", "134")["comparison"] != dict(reason=unknown):
        raise ValueError("trace comparison used a recorder window without status rows")
    base_no_status = write("baseline-no-status", baseline_rows[:-1], mode="framesOnly", metrics=[])
    options = ["--base-window", "100", "130"]
    output = command([*argv, "--compare", base_no_status, recorder, *options], quiet=True)
    if f"프레임 시간 비교 판정 불가({unknown})" not in output:
        raise ValueError(f"trace comparison used a baseline window without status rows: {output}")
    if summarize(no_status)["recorderPerFrame"] is None or "meanDifferencePct" in compare(baseline, no_status)["comparison"]:
        raise ValueError("trace whole-file summary or comparison mishandled missing status rows")

    reversed_status = write("reversed-status", [*rows[:-2], status(150, dropped=2), status(130)])
    report = summarize(reversed_status, "--window", "100", "134")
    if (report["callDrops"], report["recorderPerFrame"], report["recorderFrameReason"]) != (
            None, None, "유실 확인 불가: 상태 줄 QPC 역순"):
        raise ValueError(f"trace used reversed status rows: {report}")
    if summarize(reversed_status)["callDrops"] is not None:
        raise ValueError("trace whole-file loss accepted reversed status rows")

    report = summarize(recorder, "--window", "100", "116")
    if (report["window"], report["windowSeconds"], report["markerCount"], report["frames"]["n"],
            report["frames"]["maxNs"], report["metrics"]["skill"]["n"], report["recorderPerFrame"]["maxNs"]) != (
            [100, 116], 0.016, 1, 1, 16_000_000, 1, 90_000):
        raise ValueError(f"trace window start/end boundary mismatch: {report}")
    edge_frame = write("edge-frame", [
        frame(100, 1), call("poll", 105, 400_000), call("poll", 112, 800_000), frame(116, 2), status(121),
    ])
    report = summarize(edge_frame, "--window", "100", "110")
    if (report["frames"], report["recorderPerFrame"], report["metrics"]["poll"]["n"]) != (None, None, 1):
        raise ValueError(f"trace counted a frame crossing the window end: {report}")
    report = summarize(edge_frame, "--window", "100", "120")
    if (report["frames"]["n"], report["recorderPerFrame"]["maxNs"], report["callDrops"]) != (1, 1_200_000, 0):
        raise ValueError(f"trace did not sum all calls of a complete frame: {report}")

    edge_gap = write("edge-gap", [
        frame(100, 1), call("poll", 105, 100_000), call("poll", 120, 100_000), frame(132, 3), status(149),
    ])
    report = summarize(edge_gap, "--window", "110", "148")
    if (report["skippedFrameIntervals"], report["skippedFrameCalls"], report["outsideCalls"],
            report["metrics"]["poll"]["n"]) != (1, 2, 0, 1):
        raise ValueError(f"trace missed a frame gap crossing the window start: {report}")

    window_args = ["--base-window", "100", "115", "--recorder-window", "116", "134"]
    report = compare(baseline, recorder, *window_args)
    if (report["baseline"]["windowSeconds"], report["recorder"]["windowSeconds"],
            report["baseline"]["frames"]["n"], report["recorder"]["frames"]["n"],
            report["comparison"]["p99DifferenceMs"]) != (0.015, 0.018, 1, 1, 3):
        raise ValueError(f"trace comparison window mismatch: {report}")
    output = command([*argv, "--compare", baseline, recorder, *window_args], quiet=True)
    if not all(value in output for value in ("0.015000초, 프레임 1개", "0.018000초, 프레임 1개")):
        raise ValueError(f"trace comparison omitted window lengths or frame counts: {output}")

    other_runtime = write("other-runtime", rows, runtime="1.5.97.0")
    no_hook = write("no-hook", baseline_rows, mode="framesOnly", metrics=[], frameHook=dict(status="occupied"))
    if not compare(baseline, other_runtime)["comparison"]["reason"].startswith("런타임 불일치"):
        raise ValueError("trace comparison used different runtimes")
    if compare(no_hook, recorder)["comparison"] != dict(reason="framesOnly: frameHook=occupied"):
        raise ValueError("trace comparison used a frame hook that was not installed")
    output = command([*argv, recorder], quiet=True)
    if not all(value in output for value in ("구간 미지정", "유실 확인은 마지막 상태 줄까지")):
        raise ValueError("trace whole-file report omitted the unspecified window label")

    zero = summarize(write("zero-duration", [call("zero", 100, 0, cycles=0)]))["metrics"]["zero"]
    if zero["preempted"] or zero["steady"] != zero["recorder"] or zero["noCycles"] != 0:
        raise ValueError(f"trace misclassified zero-duration call: {zero}")

    menu = dict(call("menu", 111, 45_000, cycles=15_000), seq=1, t=11, menu="MapMenu", opening=True,
                timed=True, wallNs=40_000, outerNs=45_000, woke=False, contended=False, emitted=True,
                lookupNs=4000, observeNs=0, stateNs=0, placeNs=0, emitNs=30_000, baselineNs=0)
    with_menu = write("with-menu", [*rows, status(150, dropped=2), menu])
    with with_menu.open("ab") as stream:
        stream.write('{"type":"call","menu":"한'.encode("utf-8")[:-1])
    with_menu_report = summarize(with_menu)
    if not with_menu_report["truncatedTail"] or with_menu_report["metrics"]["menu"]["n"] != 1:
        raise ValueError(f"trace analyzer did not preserve complete rows before the truncated tail: {with_menu_report}")
    menu_report = json.loads(command([sys.executable, "-X", "utf8", REPO / "tools/menu_trace.py", with_menu, "--json"], quiet=True))
    if (menu_report["overall"]["n"], menu_report["overall"]["p99us"], menu_report["traces"][0]["dropped"],
        menu_report["slowest"][0]["classification"]) != (1, 40, 2, "preempted"):
        raise ValueError(f"unified trace menu detail mismatch: {menu_report}")
    if not menu_report["traces"][0]["truncatedTail"]:
        raise ValueError("menu trace analyzer did not report the truncated tail")
    print("trace analyzer: frame gaps, call loss, QPC windows, nested writeRecord, excluded costs, p99 rank, "
          "comparison gates, zero duration/noCycles, and truncated tails OK")


def stage12b_report(output):
    player = {"key": "player", "name": "합성 플레이어"}
    enemy = {"key": "ref=dyn:FF000001;base=Skyrim.esm:100", "name": "합성 적"}
    other = {"key": "ref=dyn:FF000002;base=Skyrim.esm:100", "name": "합성 상대"}
    item = {"key": "Skyrim.esm:123", "name": "합성 물건"}
    container = {"key": "dyn:FF000003", "name": "합성 상자"}
    noisy = {"key": "Test%20Noise.esp:ABC", "name": "합성 잡음 물건"}
    ignored = {"key": "TEST%20Ignore.esp:ABC", "name": "합성 무시 효과"}
    classes = {"damage": "detail", "damage.dot": "detail", "crisis": "critical", "hit": "detail",
               "parry": "normal", "crit": "critical", "disarm": "critical", "kill": "critical",
               "bowShot": "detail", "action": "detail", "spell.cast": "detail", "shout": "normal",
               "effect": "detail", "soul.trap": "normal", "anim": "detail", "anim.actor": "detail",
               "item": "normal", "consume": "normal", "poison.apply": "normal", "equip.combat": "detail",
               "barter.merchant": "normal", "activate": "detail", "lock": "normal", "lock.picked": "normal",
               "pickpocket": "normal", "chest": "detail", "furniture": "detail", "stat": "normal",
               "stat.baseline": "normal", "player.state": "normal", "menu": "low", "baseline": "critical",
               "combat": "normal"}
    rows = []
    file_time = datetime.fromisoformat("2026-01-01T00:00:08+00:00").timestamp()

    def add(event_type, ms, **data):
        seq = len(rows) + 1
        rows.append({"k": "ev", "seq": seq, "ms": ms, "gt": 0, "t": event_type, "c": classes[event_type], "d": data})
        return seq

    def records(events, run=RUN, **metadata):
        lines = [dict(header(run), plugin="0.3.0", **metadata)]
        last = 0
        for row in events:
            if row["k"] == "gap":
                first = last + 1
                last += sum(row["n"].values())
                lines.append(dict(row, first=first, last=last))
            else:
                last += 1
                lines.append(dict(row, seq=last))
        return [*lines, end(last)]

    def run_case(name, events, expected=0, *, options=(), other=None, open_run=False):
        lines = records(events)
        _, path = fixture(output, name, lines[:-1] if open_run else lines, other)
        os.utime(path, (file_time, file_time))
        result = command([sys.executable, "-B", REPORT_12B, "--run-file", path, "--json", *options],
                         expected, quiet=True)
        return {row["item"]: row for row in json.loads(result)["results"]}

    def require(result, expected, evidence=None):
        for item_name, status in expected.items():
            actual = result[item_name]
            if actual["status"] != status:
                raise ValueError(f"B2 {item_name}: expected {status}, got {actual}")
            if evidence and item_name in evidence:
                wanted = evidence[item_name]
                if not any(all(entry.get(key) == value for key, value in wanted.items())
                           for entry in actual["evidence"]):
                    raise ValueError(f"B2 {item_name}: missing evidence {wanted}, got {actual}")

    add("baseline", 1500)
    baseline_seq = add("stat.baseline", 1500, stats={"Locks Picked": 0, "Pockets Picked": 0, "Synthetic Stat": -1})
    hit_seq = add("damage", 1510, target=player, attacker=enemy, reported=-55, hpAfter=45, hpMax=100, bigHit=True)
    rows[hit_seq - 1]["c"] = "critical"
    rearm_seqs, recovery_seqs = [], []
    for band, low, recovery, start in ((50, 45, 0.55, 1510), (25, 20, 0.30, 2100), (10, 5, 0.15, 2700)):
        add("crisis", start, band=band, hpAfter=low, hpMax=100, attacker=enemy)
        recovery_seqs.append(add("consume", start + 50, actor=player, item=item, kind="potion",
                                 hpPct=recovery, mpPct=None, spPct=1.15))
        rearm_seqs.append(add("crisis", start + 560, band=band, hpAfter=low, hpMax=100, attacker=enemy))
    dot = dict(target=player, attacker=enemy, ticks=4, total=-1.2, minHpAfter=4, hpMax=100)
    add("damage.dot", 3270, **dot)
    add("damage.dot", 3280, **{**dot, "attacker": other})
    add("hit", 3289, target=player, cause=enemy, sourceId=123, power=False, sneak=False, bash=False, blocked=True)
    parry_seq = add("parry", 3290, target=player, sourceId=1)
    add("parry", 3291, target=enemy, sourceId=2, grade="perfect", shield=False, who="npc")
    second_parry = add("parry", 3341, target=player, sourceId=1)
    add("crit", 3350, aggressor=player, weapon=item, sneakHit=False)
    add("disarm", 3360, source=enemy, target=player)
    state_seq = add("player.state", 3370, what="killMove", value=True, baseline=False)
    kill_seq = add("kill", 3380, killer=player, victim=enemy)
    add("player.state", 3390, what="killMove", value=False, baseline=False)
    full_seq = add("bowShot", 3400, weapon=item, ammoId=1, fullDraw=True)
    short_seq = add("bowShot", 3410, weapon=item, ammo=item, fullDraw=False)
    add("action", 3420, actor=player, type=5, slot=0, source=item)
    redraw_seq = add("anim", 3430, id="player", tag="bowDrawStart", lagMs=1)
    add("anim", 3440, id="player", tag="bowDrawStart", lagMs=1)
    canceled_shot = add("bowShot", 3450, weapon=item, ammo=item, fullDraw=False)
    add("spell.cast", 3460, caster=player, spell=item)
    add("shout", 3470, shout=item)
    add("soul.trap", 3480, trapper=player, target=enemy)
    for index, classification in enumerate(("detrimental", "restore", "invisibility", "buff")):
        effect = dict(item, key=f"Skyrim.esm:{200 + index:X}")
        add("effect", 3600 + index, target=player, caster=enemy, effect=effect, classification=classification)
    mapping_seq = add("anim.actor", 3700, id="FF000001", actor=enemy)
    enemy_tag_seq = add("anim", 3710, id="FF000001", tag="weaponSwing", lagMs=8)
    add("anim", 4080, id="player", tag="blockStop", lagMs=200)
    player_tag_seq = add("anim", 4400, id="player", tag="weaponSwing", lagMs=10)
    add("poison.apply", 4500)
    add("equip.combat", 4550, actor=player, item=item, equipped=False)
    open_seq = add("menu", 4600, name="BarterMenu", opening=True)
    merchant_seq = add("barter.merchant", 4601, merchant=enemy)
    noise_seq = add("item", 4640, item=noisy, count=1, to=player, noise=True)
    item_seq = add("item", 4650, itemId=15, count=15, to=player, **{"from": enemy})
    close_seq = add("menu", 4700, name="BarterMenu", opening=False)
    add("activate", 4800, target=enemy, sneaking=True)
    add("lock", 4900, target=item, locked=True, level=25)
    add("lock", 5000, target=item, locked=False)
    lock_stat_seq = add("stat", 5100, stat="Locks Picked", value=1)
    lock_seq = add("lock.picked", 5200)
    pick_seq = add("pickpocket", 5300, numItems=1)
    pick_item_seq = add("item", 5350, item=item, count=1, to=player, **{"from": enemy})
    pick_stat_seq = add("stat", 5400, stat="Pockets Picked", value=1)
    chest_seq = add("chest", 5500)
    chest_item_seq = add("item", 5501, item=item, count=1, to=player, **{"from": container})
    enter_seq = add("furniture", 5600, furniture=item, entering=True, benchType=5)
    exit_seq = add("furniture", 5700, furniture=item, entering=False)
    sneaking_seq = add("player.state", 5800, what="sneaking", value=True, baseline=True)
    rows[sneaking_seq - 1]["c"] = "low"
    detected_seq = add("combat", 6000, actor=enemy, target=player, state=1)
    attack_seq = add("hit", 8200, target=player, cause=enemy, sourceId=123, power=False, sneak=False, bash=False, blocked=False)
    add("damage.dot", 8270, **dot)

    root, run_path = fixture(output, "b2-pass", records(rows)[:-1],
                             records([rows[0], rows[baseline_seq - 1], dict(rows[mapping_seq - 1], ms=7550)],
                                     run=PARENT, at="2026-01-01T00:00:09.600Z"))
    health = {"adapters": {
        "EffectIgnorePlugins": {"Test Ignore.esp": {"kind": "plugin", "loaded": True, "hits": 9}},
        "ItemNoisePlugins": {"Test Noise.esp": {"kind": "plugin", "loaded": True, "hits": 1}},
        "ParryPlugin": {"TestParry.esp": {"kind": "plugin", "loaded": False, "hits": 0}},
        "AnimTags": {"weaponSwing": {"kind": "tag", "loaded": None, "hits": 2}},
    }, "statBaseline": "recorded", "barterMerchantMissing": 0}
    health_path = root / "health.json"
    health_path.write_text(json.dumps(health), encoding="utf-8")
    for path in (run_path, health_path):
        os.utime(path, (file_time, file_time))
    log = root / "synthetic.log"
    log.write_text("2025-12-31T23:58:00.000Z TulliusNovelist 0.3.0 runtime test enabled=true\n"
                   "2025-12-31T23:59:00.000Z Animation enemy graph limit reached (max=45, occurrences=1)\n"
                   "2025-12-31T23:59:58.500Z TulliusNovelist 0.3.0 runtime test enabled=true\n"
                   "2026-01-01T00:00:04.000Z Animation enemy graph limit reached (max=32, occurrences=1)\n"
                   "2026-01-01T00:00:09.500Z TulliusNovelist 0.3.0 runtime test enabled=true\n"
                   "2026-01-01T00:00:10.000Z Animation enemy graph limit reached (max=45, occurrences=1)\n",
                   encoding="utf-8")
    trace = root / "trace.jsonl"
    trace_header = {"type": "header", "schema": 1, "mode": "recorder", "runtime": "test",
                    "startedUtc": "2025-12-31T23:59:58.500000Z", "startedQpc": 1000, "qpcHz": 1000}
    trace_rows = [trace_header, {"type": "call", "metric": "race.switch", "seq": 2, "qpc": 4500},
                  {"type": "call", "metric": "race.switch", "seq": 3, "qpc": 5000},
                  {"type": "status", "qpc": 9900, "dropped": 0, "pending": 0}]
    trace.write_text("".join(json.dumps(row) + "\n" for row in trace_rows), encoding="utf-8")
    optional = ("--health", health_path, "--log", log, "--trace", trace)
    cmd = [sys.executable, "-B", REPORT_12B]
    report = json.loads(command([*cmd, root, "--since", "2026-01-01T09:00:00+09:00", "--run", RUN,
                                 "--log", log, "--trace", trace, "--json"], quiet=True))
    if [run["run"] for run in report["runs"]] != [RUN]:
        raise ValueError("B2 store selection did not apply --since and --run")
    passing = {row["item"]: row for row in report["results"]}
    expected = {item_name: "통과" for item_name in passing}
    expected["adapters.ParryPlugin/TestParry.esp"] = "미관측"
    expected.update({"crisis.rearm": "판정 불가", "anim.raceSwitch": "판정 불가"})
    require(passing, expected, {
        "crisis.rearm": {"seq": rearm_seqs[-1], "previousSeq": recovery_seqs[-1] - 1, "band": 10},
        "kill.killMove": {"seq": kill_seq, "stateSeq": state_seq},
        "bowShot.sequence": {"seq": short_seq, "previousSeq": full_seq, "afterCancelSeq": canceled_shot},
        "bowShot.afterCancel": {"seq": canceled_shot, "drawSeq": redraw_seq},
        "anim.limit": {"logLine": 4, "max": 32},
        "anim.raceSwitch": {"seq": player_tag_seq, "traceSeq": 3},
        "barter.merchant": {"seq": item_seq, "merchantSeq": merchant_seq, "openSeq": open_seq, "closeSeq": close_seq},
        "lock.picked": {"seq": lock_seq, "statSeq": lock_stat_seq, "intervalMs": -100.0},
        "pickpocket": {"seq": pick_seq, "statSeq": pick_stat_seq, "itemSeq": pick_item_seq, "intervalMs": 100.0},
        "chest.item": {"seq": chest_seq, "itemSeq": chest_item_seq, "intervalMs": 1.0},
        "furniture": {"seq": exit_seq, "enterSeq": enter_seq},
        "sneaking.detected": {"seq": detected_seq, "stateSeq": sneaking_seq, "attackSeq": attack_seq},
    })
    if (passing["crisis.rearm"]["count"] != 3 or passing["anim.raceSwitch"]["count"] != 1
            or passing["anim.limit"]["count"] != 1):
        raise ValueError("B2 rearm, race switch or log scope counted unexpected evidence")
    table = command([*cmd, "--run-file", run_path, *optional], quiet=True)
    if ("영역 | 항목 | 결과 | 개수 | 이유와 근거" not in table or
            f"seq={item_seq} 상인 seq={merchant_seq} 열림 seq={open_seq} 닫힘 seq={close_seq}" not in table):
        raise ValueError(table)

    second = run_path.parent / f"20260101-000001-{PARENT}.jsonl"
    flat = output / "copied-run.jsonl"
    flat.write_bytes(run_path.read_bytes())
    for inputs in (("--run-file", flat, second), ("--run-file", flat, "--run-file", second)):
        multi = json.loads(command([*cmd, *inputs, "--json"], quiet=True))
        if {run["run"] for run in multi["runs"]} != {RUN, PARENT}:
            raise ValueError("B2 flat file or multiple run-file inputs did not select both runs")
        require({row["item"]: row for row in multi["results"]}, {"anim.actor": "통과", "stat.baseline": "통과"})

    empty = run_case("b2-empty", [])
    unavailable = {"effect.ignore", "anim.limit", "anim.raceSwitch", "adapters", "statBaseline", "barterMerchantMissing",
                   "item.noise"}
    require(empty, {name: "판정 불가" if name in unavailable else "미관측" for name in empty})
    if any("입력 없음" not in empty[name]["reason"] for name in unavailable):
        raise ValueError("B2 omitted auxiliary inputs must identify the missing file")
    filters = json.loads(command([*cmd, root, "--runs", RUN, "--since", "2026-01-01T00:00:00.001Z", "--json"],
                                 quiet=True))
    if filters["runs"]:
        raise ValueError("B2 selected an execution earlier than --since")
    require({row["item"]: row for row in filters["results"]}, {"effect.ignore": "판정 불가"})

    def invalid_rows(kind, reason, **changes):
        source = next(row for row in rows if row["t"] == kind)
        row = dict(source, **changes)
        return row, reason

    structural_cases = [
        invalid_rows("damage", "critical", c="detail"),
        invalid_rows("damage.dot", "d.ticks", d=dict(dot, ticks=True)),
        invalid_rows("crisis", "발동 조건", d={"band": 25, "hpAfter": 30, "hpMax": 100, "attacker": None}),
        invalid_rows("hit", "d.blocked", d={"target": player, "cause": enemy, "power": True, "sneak": True,
                                          "bash": False, "blocked": 1}),
        invalid_rows("crit", "d.sneakHit", d={"aggressor": player, "weapon": item}),
        invalid_rows("disarm", "참여 개체", d={"source": "wrong", "target": None}),
        invalid_rows("kill", "참여 개체", d={"killer": None, "victim": "wrong"}),
        invalid_rows("bowShot", "d.fullDraw", d={"fullDraw": 1, "weapon": item, "ammo": item}),
        invalid_rows("action", "d.slot", d={"actor": player, "type": 7, "slot": 3, "source": item}),
        invalid_rows("spell.cast", "d.spellId", d={"caster": player, "spellId": "1234"}),
        invalid_rows("shout", "d.shoutRaw", d={"shoutRaw": 123}),
        invalid_rows("effect", "d.classification", d={"target": player, "effect": item, "classification": "other"}),
        invalid_rows("soul.trap", "d.trapper", d={"trapper": False, "target": enemy}),
        invalid_rows("anim", "d.lagMs", d={"id": "player", "tag": "blockStop", "lagMs": -1}),
        invalid_rows("item", "d.noise", d={"item": noisy, "count": 1, "to": player, "noise": False}),
        invalid_rows("consume", "d.hpPct", d={"actor": player, "item": item, "kind": "food",
                                           "hpPct": "0.5", "mpPct": None, "spPct": 0.0}),
        invalid_rows("poison.apply", "빈 객체", d={"target": enemy}),
        invalid_rows("equip.combat", "0x1F4",
                     d={"actor": player, "item": {"key": "Skyrim.esm:0001f4", "name": ""}, "equipped": True}),
        invalid_rows("barter.merchant", "d.merchantRaw 금지", d={"merchantRaw": "0x123"}),
        invalid_rows("activate", "d.sneaking", d={"target": item, "sneaking": "yes"}),
        invalid_rows("lock", "d.level", d={"target": item, "locked": True}),
        invalid_rows("stat", "d.value", d={"stat": "Locks Picked", "value": False}),
    ]
    bad_schema = run_case("b2-schema", [row for row, _ in structural_cases], 1)
    for seq, (source, fragment) in enumerate(structural_cases, 1):
        item_name = "item.noise" if source["t"] == "item" else source["t"]
        require(bad_schema, {item_name: "이상"}, {item_name: {"seq": seq}})
        if fragment not in bad_schema[item_name]["evidence"][0]["reason"]:
            raise ValueError(f"B2 {item_name} did not explain evidence: {bad_schema[item_name]}")
    require(bad_schema, dict.fromkeys(("damage.bigHit", "kill.killMove", "anim.player"), "이상"))
    require(bad_schema, {"crisis.rearm": "미관측"})

    bad_log = root / "bad-limit.log"
    bad_log.write_text(log.read_text(encoding="utf-8").replace("max=32", "max=33"), encoding="utf-8")
    bad_health = root / "bad-health.json"
    bad_health.write_text(json.dumps({"adapters": {**health["adapters"], "ParryPlugin": {
        "TestParry.esp": {"kind": "plugin", "loaded": False, "hits": 1}}},
        "statBaseline": "failed", "barterMerchantMissing": 1}), encoding="utf-8")
    os.utime(bad_health, (file_time, file_time))
    broken = [dict(row) for row in rows]
    broken[second_parry - 1]["ms"] = 3340
    broken[enemy_tag_seq - 1]["d"] = dict(broken[enemy_tag_seq - 1]["d"], id="FF000003")
    broken[player_tag_seq - 1]["d"] = dict(broken[player_tag_seq - 1]["d"], tag=42)
    broken[noise_seq - 1]["d"] = {"item": noisy, "count": 1, "to": player}
    broken[-1]["ms"] = 7000
    broken.extend((
        dict(rows[mapping_seq - 1], ms=7800),
        dict(rows[enter_seq - 1], ms=7900),
        dict(rows[enter_seq - 1], ms=8000),
        dict(rows[baseline_seq - 1], ms=8100),
        dict(rows[merchant_seq - 1], ms=8200),
        dict(next(row for row in rows if row["t"] == "effect"), ms=8300,
             d={"target": player, "effect": ignored, "classification": "restore"}),
        dict(rows[lock_seq - 1], ms=8400),
        dict(rows[pick_seq - 1], ms=8500),
        dict(next(row for row in rows if row["t"] == "chest"), ms=8600),
        dict(rows[hit_seq - 1], ms=8700, c="detail",
             d={"target": player, "attacker": enemy, "reported": -0.25, "hpAfter": 5, "hpMax": 100}),
    ))
    bad_logic = run_case("b2-joins", broken, 1, options=("--health", bad_health, "--log", bad_log, "--trace", trace),
                         open_run=True)
    require(bad_logic, dict.fromkeys(("damage", "parry", "effect.ignore", "anim.player", "anim.enemy", "anim.actor",
                                    "anim.limit", "item.noise", "barter.merchant",
                                    "furniture", "stat.baseline", "adapters", "adapters.ParryPlugin/TestParry.esp",
                                    "statBaseline", "barterMerchantMissing"), "이상"),
            {"parry": {"seq": second_parry, "previousSeq": parry_seq, "intervalMs": 50.0},
             "anim.enemy": {"seq": enemy_tag_seq},
             "item.noise": {"seq": noise_seq}})
    require(bad_logic, {"damage.dot": "판정 불가", "anim.raceSwitch": "미관측", "lock.picked": "판정 불가",
                        "pickpocket": "판정 불가", "chest": "통과", "chest.item": "판정 불가"})

    # The same enemy ID in a separate run cannot resolve a tag in this run.
    orphan = run_case("b2-other-run-orphan", [rows[enemy_tag_seq - 1]], 1,
                      other=records([rows[mapping_seq - 1]], run=PARENT, at="2026-01-01T00:00:01Z"),
                      options=("--run-file", output / "b2-other-run-orphan" / "runs" / "2026-01" / second.name))
    require(orphan, {"anim.enemy": "이상"}, {"anim.enemy": {"run": RUN, "seq": 1}})

    def case(name, events, expected, *, code=0, evidence=None, **kwargs):
        try:
            result = run_case(name, events, code, **kwargs)
            require(result, expected, evidence)
        except ValueError as error:
            raise ValueError(f"{name}: {error}") from error
        return result

    def row(seq, **edits):
        return dict(rows[seq - 1], **edits)

    def gap(**counts):
        return {"k": "gap", "n": counts}

    # 1. A window must have both a merchant and a non-noise item or gold transfer.
    noise_window = [row(seq) for seq in (open_seq, merchant_seq, noise_seq, close_seq)]
    case("r01-noise-only", noise_window, {"barter.merchant": "미관측"},
         evidence={"barter.merchant": {"openSeq": 1, "closeSeq": 4, "reason": "잡음을 제외한 물품·금화 이동 미관측"}})
    real_window = [row(seq) for seq in (open_seq, merchant_seq, item_seq, close_seq)]
    self_move = row(item_seq, d={"from": player, "to": player, "item": item, "count": 1})
    case("r01-player-self-transfer", [*real_window[:2], self_move, real_window[-1]], {"barter.merchant": "미관측"},
         evidence={"barter.merchant": {"openSeq": 1, "closeSeq": 4, "reason": "잡음을 제외한 물품·금화 이동 미관측"}})
    later_noise = [dict(event, ms=event["ms"] + 200) for event in noise_window]
    case("r01-missing-transfer", real_window + later_noise, {"barter.merchant": "미관측"},
         evidence={"barter.merchant": {"openSeq": 5, "closeSeq": 8}})
    case("r01-missing-merchant", real_window + [dict(event, ms=event["ms"] + 200)
                                                for event in (real_window[0], real_window[2], real_window[3])],
         {"barter.merchant": "판정 불가"},
         evidence={"barter.merchant": {"openSeq": 5, "reason": "거래창 안의 상인 개체 미관측"}})

    # 2. A different run's adapter settings cannot create a leak or a positive hit.
    health_items = dict.fromkeys(("effect.ignore", "item.noise", "adapters", "statBaseline",
                                  "barterMerchantMissing"), "판정 불가")
    effect_row = next(event for event in rows if event["t"] == "effect")
    leak = dict(effect_row, d={"target": player, "effect": ignored, "classification": "restore"})
    unmarked = row(noise_seq, d={"item": noisy, "count": 1, "to": player})
    diagnostics = ("--health", health_path, "--log", log)
    case("r02-no-process", [leak, unmarked], health_items, options=("--health", health_path), open_run=True)
    closed_flat = output / "r02-unproven-last-run.jsonl"
    closed_flat.write_bytes(b"".join(crc_line(entry) for entry in records([rows[0], leak, unmarked])))
    os.utime(closed_flat, (file_time, file_time))
    flat_report = json.loads(command([*cmd, "--run-file", closed_flat, *diagnostics, "--json"], quiet=True))
    require({entry["item"]: entry for entry in flat_report["results"]}, health_items)
    prior_store, prior_path = fixture(output, "r02-earlier-run", records([rows[0], leak, unmarked]),
                                      records([row(mapping_seq, ms=6500)], run=PARENT, at="2026-01-01T00:00:05Z"))
    for path in (prior_path, prior_path.with_name(second.name)):
        os.utime(path, (file_time, file_time))
    prior_report = json.loads(command([*cmd, prior_store, "--run", RUN, *diagnostics, "--json"], quiet=True))
    require({entry["item"]: entry for entry in prior_report["results"]}, health_items)
    inherited_health = root / "inherited-health.json"
    inherited_health.write_text(json.dumps(dict(health, barterMerchantMissing=1)), encoding="utf-8")
    os.utime(inherited_health, (file_time, file_time))
    last_report = json.loads(command([*cmd, prior_store, "--run", PARENT, "--health", inherited_health,
                                      "--log", log, "--json"], quiet=True))
    last_findings = {entry["item"]: entry for entry in last_report["results"]}
    require(last_findings, {item_name: "판정 불가" for item_name in health_items if item_name != "item.noise"})
    require(last_findings, {f"adapters.{group}/{name}": "판정 불가"
                            for group, table in health["adapters"].items() for name in table})
    multi_report = json.loads(command([*cmd, prior_store, *diagnostics, "--json"], quiet=True))
    require({entry["item"]: entry for entry in multi_report["results"]}, health_items)
    stale = root / "stale-health.json"
    stale.write_bytes(health_path.read_bytes())
    os.utime(stale, (file_time + 65, file_time + 65))
    case("r02-stale-health", [rows[0], leak, unmarked], health_items,
         options=("--health", stale, "--log", log), open_run=True)

    # 3. A quiet interval in the event stream cannot establish acceptance of a recovery sample.
    recovery = row(recovery_seqs[0])
    prior_crisis = row(recovery_seqs[0] - 1)
    next_crisis = row(rearm_seqs[0])
    damage = row(hit_seq, ms=recovery["ms"] + 250, c="detail",
                 d={"target": player, "attacker": enemy, "reported": -30, "hpAfter": 40, "hpMax": 100})
    before_rearm = prior_crisis, recovery
    case("r03-interrupted-recovery", [*before_rearm, damage, next_crisis], {"crisis.rearm": "판정 불가"})
    case("r03-no-quiet-window", [*before_rearm, dict(next_crisis, ms=recovery["ms"] + 500)],
         {"crisis.rearm": "판정 불가"})
    case("r03-damage-gap", [*before_rearm, gap(damage=1), next_crisis], {"crisis.rearm": "판정 불가"})
    case("r03-earlier-quiet-sample", [*before_rearm, dict(recovery, ms=2200), gap(damage=1),
                                     dict(next_crisis, ms=3070)], {"crisis.rearm": "판정 불가"},
         evidence={"crisis.rearm": {"seq": 5, "previousSeq": 1, "band": 50}})
    loading = row(open_seq, ms=recovery["ms"] + 100, d={"name": "Loading Menu", "opening": False})
    case("r03-normal-loading-menu", [*before_rearm, loading, next_crisis], {"crisis.rearm": "판정 불가"},
         evidence={"crisis.rearm": {"seq": 4, "previousSeq": 1}})
    load_trace = root / "failed-load.jsonl"
    load_trace.write_text("".join(json.dumps(entry) + "\n" for entry in (
        trace_header, {"type": "call", "metric": "load", "qpc": 2700},
        trace_rows[-1])), encoding="utf-8")
    from_trace = case("r03-failed-load-trace-only", [rows[0], *before_rearm, next_crisis], {"crisis.rearm": "미관측"},
                      options=("--log", log, "--trace", load_trace))
    if from_trace["crisis.rearm"]["count"]:
        raise ValueError("r03-failed-load-trace-only: recovery must not join across a trace-only loading boundary")

    # 4. Two nearby submissions can share a poll. One summary cannot test spacing.
    dot_row = rows[-1]
    case("r04-no-pair", [dot_row], {"damage.dot": "미관측"})
    case("r04-one-poll", [dict(dot_row, ms=3000), dict(dot_row, ms=3300)], {"damage.dot": "판정 불가"},
         evidence={"damage.dot": {"previousSeq": 1, "seq": 2, "intervalMs": 300}})
    case("r04-delayed-poll", [dict(dot_row, ms=5500), dict(dot_row, ms=10025)], {"damage.dot": "판정 불가"},
         evidence={"damage.dot": {"previousSeq": 1, "seq": 2, "intervalMs": 4525}})
    case("r04-poll-margin", [dict(dot_row, ms=3000), dict(dot_row, ms=7750)], {"damage.dot": "판정 불가"})
    cut = dict(dot_row, ms=4200, d=dict(dot, partial=True))
    case("r04-cut-by-save", [dict(dot_row, ms=3000), cut, dict(dot_row, ms=6100)], {"damage.dot": "미관측"})
    case("r04-partial-false", [dict(cut, d=dict(dot, partial=False))], {"damage.dot": "이상"}, code=1)
    breath = dict(dot_row, d=dict(dot, ticks=290, total=-609.0))
    case("r04-large-ticks", [dict(breath, ms=3000), dict(breath, ms=8250)], {"damage.dot": "통과"})
    case("r04-positive-total", [dict(breath, d=dict(dot, total=1.2))], {"damage.dot": "이상"}, code=1)

    def ticks(count, interval, **fields):
        return [row(hit_seq, ms=3000 + index * interval, c="detail",
                    d={"target": player, "attacker": enemy, "reported": -2.1, "hpAfter": 90, "hpMax": 100, **fields})
                for index in range(count)]

    case("r04-stream-start", ticks(7, 16.5), {"damage.dot": "미관측"})
    case("r04-separate-hits", ticks(20, 98), {"damage.dot": "미관측"})
    case("r04-stream-left", ticks(40, 16.5), {"damage.dot": "이상"}, code=1,
         evidence={"damage.dot": {"seq": 1, "rows": 40, "durationMs": 643.5}})
    # The load call in failed-load.jsonl is at 1700 ms on the recorder's clock.
    around_load = [dict(tick, ms=start + index * 20)
                   for start in (1550, 1710) for index, tick in enumerate(ticks(8, 0))]
    case("r04-stream-across-load", [rows[0], *around_load], {"damage.dot": "이상"}, code=1,
         evidence={"damage.dot": {"rows": 16, "durationMs": 300}})
    case("r04-streams-split-by-load", [rows[0], *around_load], {"damage.dot": "미관측"},
         options=("--log", log, "--trace", load_trace))

    # 5. Both a complete interval and continuous state are required for a kill join.
    state, kill, close = (row(seq) for seq in (state_seq, kill_seq, kill_seq + 1))
    case("r05-open-interval", [state, kill], {"kill.killMove": "판정 불가"}, open_run=True)
    case("r05-state-gap", [state, gap(**{"player.state": 1}), kill, close], {"kill.killMove": "판정 불가"},
         evidence={"kill.killMove": {"seq": 1, "closeSeq": 4}})

    # 6. Stat rows need a predecessor, and theft needs a confirmed actor-to-player item transfer.
    lock_baseline = [rows[0], row(baseline_seq)]
    case("r06-unchanged-stat", [*lock_baseline, row(lock_stat_seq, d={"stat": "Locks Picked", "value": 0}),
                               row(lock_seq)], {"lock.picked": "판정 불가"})
    case("r06-stat-no-previous", [row(lock_stat_seq), row(lock_seq)], {"lock.picked": "판정 불가"})
    case("r06-stat-with-predecessor", [row(lock_stat_seq), row(lock_seq),
                                      row(lock_stat_seq, ms=5210, d={"stat": "Locks Picked", "value": 2})],
         {"lock.picked": "통과"}, evidence={"lock.picked": {"statSeq": 3, "previousSeq": 1}})
    pocket = [*lock_baseline, row(mapping_seq), row(pick_seq)]
    case("r06-theft-no-transfer", [*pocket, row(pick_stat_seq)], {"pickpocket": "판정 불가"})
    case("r06-theft-wrong-direction", [*pocket, row(pick_item_seq, d={"from": player, "to": enemy,
                                                                  "item": item, "count": 1}), row(pick_stat_seq)],
         {"pickpocket": "판정 불가"})
    case("r06-theft-from-container", [*pocket, row(pick_item_seq, d={"from": item, "to": player,
                                                                  "item": item, "count": 1}), row(pick_stat_seq)],
         {"pickpocket": "판정 불가"})
    case("r06-theft-actor-key-alone", [*lock_baseline, row(pick_seq), row(pick_item_seq), row(pick_stat_seq)],
         {"pickpocket": "통과"}, evidence={"pickpocket": {"seq": 3, "itemSeq": 4, "statSeq": 5}})
    case("r06-theft-noise-item", [*pocket, row(pick_item_seq, d=dict(row(pick_item_seq)["d"], noise=True)),
                                 row(pick_stat_seq)], {"pickpocket": "통과"})
    chest, loot = row(chest_seq), row(chest_item_seq)
    case("r06-chest-notification-alone", [chest], {"chest": "통과", "chest.item": "판정 불가"})
    case("r06-chest-item-first", [row(chest_item_seq, ms=5400), chest], {"chest.item": "통과"},
         evidence={"chest.item": {"seq": 2, "itemSeq": 1, "intervalMs": -100.0}})
    case("r06-chest-item-late", [chest, row(chest_item_seq, ms=5601)], {"chest.item": "판정 불가"})
    case("r06-chest-one-item-for-two", [chest, loot, row(chest_seq, ms=5502)], {"chest.item": "판정 불가"},
         evidence={"chest.item": {"seq": 3}})
    # Taking everything leaves several item rows, but one container is looted once.
    case("r06-chest-repeated", [chest, loot, row(chest_item_seq, ms=5502), row(chest_seq, ms=5503)],
         {"chest.item": "판정 불가"}, evidence={"chest.item": {"seq": 4}})
    case("r06-two-chests", [chest, loot, row(chest_item_seq, ms=5502, d=dict(loot["d"], **{"from": other})),
                            row(chest_seq, ms=5503)],
         {"chest.item": "통과"}, evidence={"chest.item": {"seq": 4, "itemSeq": 3}})
    for name, moved in (("put-in", {"item": item, "count": 1, "from": player, "to": container}),
                        ("no-source", {"item": item, "count": 1, "to": player})):
        case(f"r06-chest-{name}", [chest, row(chest_item_seq, d=moved)], {"chest.item": "판정 불가"})

    # 7. Two different pieces of furniture cannot both be open.
    enter, leave = row(enter_seq), row(exit_seq)
    another_enter = row(enter_seq, ms=5650, d={"furniture": other, "entering": True})
    another_leave = row(exit_seq, ms=5750, d={"furniture": other, "entering": False})
    case("r07-overlapping-furniture", [enter, another_enter, leave, another_leave], {"furniture": "이상"}, code=1,
         evidence={"furniture": {"seq": 2, "previousSeq": 1}})
    case("r07-possible-missing-exit", [enter, gap(furniture=1), another_enter, another_leave],
         {"furniture": "판정 불가"})
    case("r07-gap-between-pair", [enter, gap(furniture=1), leave], {"furniture": "판정 불가"})
    raw_enter = row(enter_seq, d={"furnitureRaw": "0x123", "entering": True})
    raw_leave = row(exit_seq, d={"furnitureRaw": "0x123", "entering": False})
    for name, pair in (("raw-enter", [raw_enter, leave]), ("raw-exit", [enter, raw_leave]),
                       ("both-raw", [raw_enter, raw_leave])):
        case(f"r07-{name}", pair, {"furniture": "판정 불가"},
             evidence={"furniture": {"seq": 2, "enterSeq": 1, "reason": "furnitureRaw가 있어 가구 키를 대조할 수 없음"}})

    # 8. Unselected starts still bound log and trace evidence.
    boundary_log = root / "boundary.log"
    boundary_log.write_text(
        "2025-12-31T23:59:58.500Z TulliusNovelist 0.3.0 runtime test enabled=true\n"
        "2025-12-31T23:59:59.750Z Animation enemy graph limit reached (max=45, occurrences=1)\n"
        "2026-01-01T00:00:05.750Z Animation enemy graph limit reached (max=45, occurrences=1)\n"
        "2026-01-01T00:00:06.250Z Animation enemy graph limit reached (max=45, occurrences=1)\n", encoding="utf-8")
    early = [entry for entry in rows if entry["ms"] <= 6000] + [dict(event(1), ms=7400)]
    boundary_store, boundary_path = fixture(output, "r08-log-boundary", records(early),
                                            records([rows[-1]], run=PARENT, at="2026-01-01T00:00:06Z"))
    for inputs in ((boundary_store, "--run", RUN), ("--run-file", boundary_path)):
        log_report = json.loads(command([*cmd, *inputs, "--log", boundary_log, "--json"], quiet=True))
        log_result = {entry["item"]: entry for entry in log_report["results"]}
        require(log_result, {"anim.limit": "판정 불가"})
        if [entry["logLine"] for entry in log_result["anim.limit"]["evidence"]] != [2, 3, 4]:
            raise ValueError("r08-log-boundary: exact 250 ms limits must have no run assignment")
    late_limit = root / "flat-limit.log"
    late_limit.write_text("2025-12-31T23:59:58.500Z TulliusNovelist 0.3.0 runtime test enabled=true\n"
                          "2026-01-01T00:00:03.750Z Animation enemy graph limit reached (max=32, occurrences=1)\n",
                          encoding="utf-8")
    catalog, catalog_path = fixture(output, "r08-flat-next", records([rows[0], dict(event(1), ms=5000)]),
                                    records([dict(event(1), ms=5050)], run=PARENT, at="2026-01-01T00:00:03.550Z"))
    flat_prior = output / "r08-flat-prior.jsonl"
    flat_prior.write_bytes(catalog_path.read_bytes())
    for inputs in ((catalog, "--run", RUN), ("--run-file", flat_prior)):
        result = json.loads(command([*cmd, *inputs, "--log", late_limit, "--json"], quiet=True))
        require({entry["item"]: entry for entry in result["results"]}, {"anim.limit": "판정 불가"})
    for name, replacement, log_option in (
        ("dropped", dict(trace_rows[-1], dropped=1), ("--log", log)),
        ("pending", dict(trace_rows[-1], pending=1), ("--log", log)),
        ("no-status", {"type": "call", "metric": "poll", "qpc": 9900}, ("--log", log)),
        ("no-log", trace_rows[-1], ()),
    ):
        bad_trace = root / f"{name}.jsonl"
        bad_trace.write_text("".join(json.dumps(entry) + "\n" for entry in [*trace_rows[:-1], replacement]),
                             encoding="utf-8")
        result = case(f"r08-trace-{name}", rows, {"anim.raceSwitch": "판정 불가"},
                      options=("--trace", bad_trace, *log_option))
        if name == "pending" and (result["anim.raceSwitch"]["count"] or
                                  "pending=1" not in result["anim.raceSwitch"]["reason"]):
            raise ValueError(f"r08-trace-pending: expected incomplete trace evidence, got {result['anim.raceSwitch']}")

    clipped_trace = root / "clipped.jsonl"
    clipped_trace.write_text("".join(json.dumps(entry) + "\n" for entry in (
        trace_header, {"type": "call", "metric": "race.switch", "seq": 2, "qpc": 4990}, trace_rows[-1])),
        encoding="utf-8")
    clipped, _ = fixture(output, "r08-trace-next", records([dict(rows[0], ms=1600), row(player_tag_seq, ms=4000)]),
                         records([rows[-1]], run=PARENT, at="2026-01-01T00:00:02.450Z"))
    clipped_report = json.loads(command([*cmd, clipped, "--run", RUN, "--log", log, "--trace", clipped_trace,
                                         "--json"], quiet=True))
    require({entry["item"]: entry for entry in clipped_report["results"]}, {"anim.raceSwitch": "미관측"})

    # 9. Test the field combinations and baseline order independently.
    ignored_damage = {"target": player, "attacker": None, "hpAfter": 100, "hpMax": 100,
                      "reported": 0, "ignored": True}
    case("r09-valid-ignored", [row(hit_seq, c="detail", d=dict(ignored_damage, hpAfter=hp))
                               for hp in (99.99, 100, 100.5)], {"damage": "통과"})
    for name, edits in (("attacker", {"attacker": enemy}), ("unverified", {"attackerUnverified": True}),
                         ("null-health", {"hpAfter": None}), ("partial-health", {"hpAfter": 50}),
                         ("below-tolerance", {"hpAfter": 99.989})):
        case(f"r09-ignored-{name}", [row(hit_seq, c="detail", d=dict(ignored_damage, **edits))],
             {"damage": "이상"}, code=1)
    case("r09-dynamic-runtime-id", [row(mapping_seq, d={"id": "FF000001", "actor": other}), row(enemy_tag_seq)],
         {"anim.actor": "이상", "anim.enemy": "이상"}, code=1)
    case("r09-baseline-order", [row(baseline_seq), rows[0]], {"stat.baseline": "이상"}, code=1)
    case("r09-baseline-gap", [gap(baseline=1), row(baseline_seq)], {"stat.baseline": "판정 불가"})

    # 10. Classification changes do not create a new target/caster/effect window.
    repeated = dict(effect_row, ms=effect_row["ms"] + 1, d=dict(effect_row["d"], classification="buff"))
    case("r10-repeat-effect", [effect_row, repeated], {"effect": "이상"}, code=1,
         evidence={"effect": {"seq": 2, "previousSeq": 1, "intervalMs": 1}})
    for name, boundary in (("loading-menu", dict(loading, ms=effect_row["ms"])), ("menu-gap", gap(menu=1))):
        case(f"r10-{name}-keeps-window", [effect_row, boundary, repeated], {"effect": "이상"}, code=1,
             evidence={"effect": {"seq": 3, "previousSeq": 1, "intervalMs": 1}})
    effect_trace = root / "effect-revert.jsonl"
    effect_trace.write_text("".join(json.dumps(entry) + "\n" for entry in (
        trace_header, {"type": "call", "metric": "revert", "qpc": 4650}, trace_rows[-1])), encoding="utf-8")
    case("r10-revert-resets-window", [rows[0], effect_row, dict(repeated, ms=3700)], {"effect": "미관측"},
         options=("--log", log, "--trace", effect_trace))
    for interval, status, code in ((1900, "이상", 1), (1901, "판정 불가", 0), (1982, "판정 불가", 0),
                                   (2000, "판정 불가", 0), (2001, "미관측", 0)):
        case(f"r10-effect-interval-{interval}", [effect_row, dict(repeated, ms=effect_row["ms"] + interval)],
             {"effect": status}, code=code, evidence={"effect": {"intervalMs": interval}} if interval <= 2000 else None)
    saturated = [dict(effect_row, ms=effect_row["ms"] - 1,
                      d=dict(effect_row["d"], effect=dict(item, key=f"Test.esp:{index:X}"))) for index in range(4096)]
    case("r10-capacity", [*saturated, effect_row, repeated], {"effect": "판정 불가"},
         evidence={"effect": {"seq": 4098, "previousSeq": 4097}})
    case("r10-capacity-with-gap", [gap(effect=4096), effect_row, repeated], {"effect": "판정 불가"})

    # 11. The checklist is handled separately.
    # 12. Find ordered shots and use the sneaking state at the moment the enemy finds the player.
    case("r12-reverse-bow", [row(short_seq, ms=3400), row(full_seq, ms=3410)],
         {"bowShot": "통과", "bowShot.sequence": "미관측", "bowShot.afterCancel": "판정 불가"})
    cancel_sequence = [row(seq) for seq in range(redraw_seq - 1, canceled_shot + 1)]
    case("r12-cancel-before-two-shots", [*cancel_sequence, row(full_seq, ms=3460), row(short_seq, ms=3470)],
         {"bowShot.sequence": "미관측", "bowShot.afterCancel": "통과"})
    case("r12-missing-cancel-shot", [row(full_seq), row(short_seq)], {"bowShot.sequence": "미관측"})
    split, _ = fixture(output, "r12-bow-split", records([row(full_seq), row(short_seq)]),
                        records(cancel_sequence, run=PARENT, at="2026-01-01T00:00:02Z"))
    split_result = json.loads(command([*cmd, split, "--json"], quiet=True))
    require({entry["item"]: entry for entry in split_result["results"]},
            {"bowShot.sequence": "미관측", "bowShot.afterCancel": "통과"})
    case("r12-bow-gap", [row(full_seq), gap(bowShot=1), row(short_seq)], {"bowShot.sequence": "판정 불가"})
    case("r12-cancel-short-missing", [row(seq) for seq in range(redraw_seq - 1, canceled_shot)] +
         [row(canceled_shot, d=dict(row(canceled_shot)["d"], fullDraw=True))], {"bowShot.afterCancel": "판정 불가"})
    sneaking = row(sneaking_seq)
    detected = row(detected_seq)
    attack = row(attack_seq)
    standing = dict(sneaking, d={"what": "sneaking", "value": False, "baseline": True})
    # The recorder polls sneaking and writes only changes, so the last row before the event holds until the next change.
    for name, state_rows, status in (
        ("crouched-later", [standing, dict(sneaking, ms=detected["ms"] + 900)], "미관측"),
        ("crouched-within-poll", [standing, dict(sneaking, ms=detected["ms"] + 100)], "판정 불가"),
        ("stood-within-poll", [sneaking, dict(standing, ms=detected["ms"] + 100)], "판정 불가"),
        ("stood-later", [sneaking, dict(standing, ms=detected["ms"] + 900)], "통과"),
        ("state-missing", [dict(sneaking, ms=detected["ms"] + 900)], "판정 불가"),
        ("state-lost", [sneaking, gap(**{"player.state": 1})], "판정 불가"),
    ):
        case(f"r12-{name}", [*state_rows, detected, attack], {"sneaking.detected": status})
    # A lost change is written at a later poll, so a gap between the event and that row leaves the moment open.
    case("r12-state-lost-after", [sneaking, detected, gap(**{"player.state": 1}), dict(standing, ms=detected["ms"] + 900),
                                  attack], {"sneaking.detected": "판정 불가"})

    # An idle enemy that finds the player writes state 1 without state 2, and then attacks.
    def strike(ms):
        return dict(attack, ms=ms, d=dict(attack["d"], target=enemy, cause=player))

    def on(target, event):
        return dict(event, d=dict(event["d"], target=target))

    again = dict(detected, ms=detected["ms"] + 500)
    for name, combat_rows, status in (
        ("no-attack", [detected, again], "판정 불가"),
        ("late-attack", [detected, dict(attack, ms=detected["ms"] + 10_100)], "판정 불가"),
        ("struck-first", [strike(detected["ms"] - 5), detected, attack], "미관측"),
        ("struck-in-same-moment", [detected, strike(detected["ms"] + 32), attack], "미관측"),
        ("fought-back", [detected, strike(detected["ms"] + 500), attack], "통과"),
        ("strike-lost", [gap(hit=1), detected, attack], "판정 불가"),
        ("strike-lost-after", [detected, gap(hit=1), attack], "판정 불가"),
        ("companion-first", [on(other, detected), again, attack], "미관측"),
        ("other-attacker", [detected, dict(attack, d=dict(attack["d"], cause=other))], "판정 불가"),
    ):
        case(f"r12-found-{name}", [sneaking, *combat_rows], {"sneaking.detected": status})
    case("r12-found-standing", [standing, detected, attack], {"sneaking.detected": "미관측"})

    # An enemy that gives up writes state 2 and 1 in one frame. Its next state 1 starts a new fight.
    fight = dict(detected, ms=detected["ms"] - 3000)
    seen_standing = [dict(standing, ms=fight["ms"] - 100), fight]
    then_hidden = [*seen_standing, dict(sneaking, ms=fight["ms"] + 900)]
    searching = dict(detected, ms=detected["ms"] - 1000, d=dict(detected["d"], state=2))
    gave_up = [searching, dict(detected, ms=searching["ms"] + 0.5)]
    # State 2 and then 1 also comes in the middle of a melee, so it does not show that the enemy found the player.
    back_to_fight = [searching, dict(detected, ms=searching["ms"] + 15), attack]
    for name, combat_rows, status in (
        ("gave-up", [*then_hidden, *gave_up], "미관측"),
        ("gave-up-found-again", [*then_hidden, strike(fight["ms"] + 950), *gave_up, detected, attack], "통과"),
        ("gave-up-struck-again", [*then_hidden, *gave_up, strike(detected["ms"] - 5), detected, attack], "미관측"),
        ("search-to-fight-hidden", [*then_hidden, *back_to_fight], "판정 불가"),
        ("search-to-fight-standing", [*seen_standing, *back_to_fight], "미관측"),
        ("companion-target", [sneaking, on(other, searching), on(other, detected), attack], "미관측"),
        ("target-changed", [sneaking, on(other, searching), detected, attack], "미관측"),
    ):
        case(f"r12-{name}", combat_rows, {"sneaking.detected": status})

    # 13. A valid run cannot hide an unreadable, explicitly named second file.
    for name, first_line in (("empty", b""), ("partial", b'{"k":"run"'), ("missing", None)):
        unreadable = root / f"r13-{name}.jsonl"
        if first_line is not None:
            unreadable.write_bytes(first_line)
        command([*cmd, "--run-file", run_path, unreadable, "--json"], 2, unreadable.name, quiet=True)

    print("B2 report: 사건 등급·필드, 조인과 경계, 진단 입력, 다중 실행, 표·JSON과 종료 코드 확인")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("core", type=Path)
    parser.add_argument("replay", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    base = args.output.resolve()
    base.mkdir(parents=True, exist_ok=True)
    output = Path(mkdtemp(prefix="stage1-", dir=base))
    print(f"stage 1 test artifacts: {output}", flush=True)
    core, replay, crashes = (output / name for name in ("core", "replay", "crashes"))
    traces = sorted(TRACES.glob("*.trace"))
    if len(traces) != 8:
        raise ValueError("expected eight stage 1 traces")
    command([args.core, core])
    command([args.replay, "--store", replay, *traces])
    command([sys.executable, Path(__file__).with_name("crash_test.py"), args.core, crashes])
    mismatch = output / "wrong-parent.trace"
    text = (TRACES / "autotest-branch.trace").read_text(encoding="utf-8")
    mismatch.write_text(text.replace("cssave\tU2\tU1\tok", "cssave\tU2\t-\tok"), encoding="utf-8")
    command([args.replay, "--store", replay, mismatch], 1, "U2 expected parent -, got U1", quiet=True)
    print("condition 1 mismatch: wrong expected parent refused with exit 1 and trace line")
    stores = [store for base in (core, replay, crashes) for store in base.iterdir()
              if store.is_dir() and store.name != "future"]
    for store in stores:
        check(store)
    points = [manifest(base) for base in (core, crashes)]
    print(f"condition 6: {len(stores)} intact stores accepted, {sum(c for c, _ in points)} points "
          f"checked, {sum(g for _, g in points)} gaps returned exit 2")
    condition6(output / "damage")
    stage12a_output(core)
    external_text_output(core)
    stage12a_checker(output / "stage12a")
    gap_reason_boundaries(output / "stage12a")
    stage12a_report(output / "stage12a")
    stage12a_autotest(output / "stage12a")
    stage12b_report(output / "stage12b")
    menu_trace_output(output / "menu-trace")
    trace_report_output(output / "trace-report")
    target = output.resolve(strict=True)
    if target.parent != base:
        raise ValueError(f"test artifact directory escaped {base}")
    shutil.rmtree(target)
    print("stage 1 test artifacts removed")


if __name__ == "__main__":
    main()
