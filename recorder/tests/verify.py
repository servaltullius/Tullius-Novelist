"""Run the stage 1 replay, core, crash, and independent store checks."""
import argparse
from pathlib import Path
import json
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
    target = output.resolve(strict=True)
    if target.parent != base:
        raise ValueError(f"test artifact directory escaped {base}")
    shutil.rmtree(target)
    print("stage 1 test artifacts removed")


if __name__ == "__main__":
    main()
