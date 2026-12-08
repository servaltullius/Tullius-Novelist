"""Run the stage 1 replay, core, crash, and independent store checks."""
import argparse
from collections import Counter
from pathlib import Path
import json
import math
import shutil
import subprocess
import sys
from tempfile import mkdtemp
import zlib


REPO = Path(__file__).resolve().parents[2]
CHECK = REPO / "tools/check_store.py"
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
        '{"perf":{"death":{"p99us":21},"save":{"maxUs":1001}}}', encoding="ascii")
    result = check(root, expected=0, reason="death p99 21 us")
    if "save max 1001 us" not in result:
        raise ValueError(result)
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
    target = output.resolve(strict=True)
    if target.parent != base:
        raise ValueError(f"test artifact directory escaped {base}")
    shutil.rmtree(target)
    print("stage 1 test artifacts removed")


if __name__ == "__main__":
    main()
