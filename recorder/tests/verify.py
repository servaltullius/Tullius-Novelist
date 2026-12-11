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
    menu_trace_output(output / "menu-trace")
    trace_report_output(output / "trace-report")
    target = output.resolve(strict=True)
    if target.parent != base:
        raise ValueError(f"test artifact directory escaped {base}")
    shutil.rmtree(target)
    print("stage 1 test artifacts removed")


if __name__ == "__main__":
    main()
