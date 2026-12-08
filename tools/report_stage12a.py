"""기록기 1-2a 실기 점검 결과를 저장소에서 읽습니다."""
import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
import json
import math
import os
from pathlib import Path
from statistics import median
import sys

# Keep the sibling checker importable under python -I or PYTHONSAFEPATH.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_store  # noqa: E402


# recorder/src/Events.cpp의 menuNames에서 실제 menu 사건이 나오는 순서.
MENUS = ("MapMenu", "Loading Menu", "Dialogue Menu", "BarterMenu", "ContainerMenu",
         "Crafting Menu", "Lockpicking Menu", "Sleep/Wait Menu", "Console", "GiftMenu")
MAP, LOADING = MENUS[:2]
# The checklist treats the gift menu as optional because few saves can open it.
OPTIONAL_MENUS = ("GiftMenu",)
WALK_EVENTS = ("location", "cell")
TRAVEL_WINDOW_MS = 5000
PASS, UNSEEN, ANOMALY = "통과", "미관측", "이상"
UNAVAILABLE = "판정 불가"
BASE_SAVE = "TN_autotest_base"
AUTOTEST_STAGES = {
    "prepare": ("main", "load", "P1", "P2"),
    "game": ("main", "load", "G0", "G1", "G2", "G3", "G4", "G5", "G6a", "G6b", "G7", "G8"),
    "coc": ("main", "C1", "C2"),
}


def as_object(value):
    return value if isinstance(value, dict) else {}


def objects(value):
    if isinstance(value, list):
        yield from (entry for entry in value if isinstance(entry, dict))


def display(value):
    return json.dumps(value, ensure_ascii=False)


def counts_text(counts):
    return ", ".join(f"{key} {value}건" for key, value in counts.items()) or "없음"


def timestamp(value):
    if value.endswith("Z"):
        value = value[:-1] + "+00:00"
    parsed = datetime.fromisoformat(value)
    return parsed if parsed.tzinfo is not None else parsed.replace(tzinfo=timezone.utc)


def since_arg(value):
    try:
        return timestamp(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("ISO 시각이 필요합니다") from error


def run_id_arg(value):
    if not check_store.identifier(value):
        raise argparse.ArgumentTypeError("runId는 소문자 16진수 32자리입니다")
    return value


def eligible(header, args):
    try:
        version = tuple(int(part) for part in header["plugin"].split("."))
        return (len(version) == 3 and version >= (0, 2, 0)
                and (not args.runs or header["run"] in args.runs)
                and (args.since is None or timestamp(header["at"]) >= args.since))
    except ValueError:
        return False


@dataclass
class RecordedRun:
    header: dict
    events: list = field(default_factory=list)
    saves: list = field(default_factory=list)
    gaps: list = field(default_factory=list)

    @property
    def short_id(self):
        return self.header["run"][:8]


def read_runs(args):
    for path in sorted(args.store.glob("runs/*/*.jsonl")):
        run = None
        try:
            with path.open("rb") as source:
                for index, raw in enumerate(source):
                    if not raw.endswith(b"\n"):
                        break
                    try:
                        row = check_store.checked_line(raw)
                        kind = row.get("k")
                        if index == 0:
                            if kind != "run":
                                break
                            check_store.read_header(row)
                            if not eligible(row, args):
                                break
                            run = RecordedRun(row)
                        elif kind == "ev":
                            if (check_store.number(row.get("seq"), 1)
                                    and check_store.finite_number(row.get("ms")) and row["ms"] >= 0
                                    and isinstance(row.get("t"), str) and isinstance(row.get("d"), dict)):
                                run.events.append(row)
                        elif kind == "save":
                            run.saves.append(row)
                        elif kind == "gap":
                            run.gaps.append(row)
                    except (ValueError, RecursionError):
                        if index == 0:
                            break
                        continue
        except OSError as error:
            print(f"  실행 파일 읽기 실패 — {path.name} — {error}")
        if run is not None:
            run.events.sort(key=lambda row: row["seq"])
            yield run


def read_health(root, *, accept_mtime=None):
    try:
        with (root / "health.json").open(encoding="utf-8") as source:
            if accept_mtime is not None:
                modified = datetime.fromtimestamp(os.fstat(source.fileno()).st_mtime, timezone.utc)
                if not accept_mtime(modified):
                    return None
            health = check_store.json_value(source.read())
        if not isinstance(health, dict):
            raise ValueError("JSON 객체가 필요합니다")
        return health
    except FileNotFoundError:
        return None
    except (OSError, ValueError, RecursionError) as error:
        print(f"health.json 읽기 실패 — {error}")
        return None


def event_id(run, event):
    return f'{run.short_id} seq={event["seq"]}'


def report_runs(runs):
    print("\n실행 목록")
    for run in runs:
        header = run.header
        elapsed = run.events[-1]["ms"] - run.events[0]["ms"] if run.events else None
        span = f"{elapsed:g} ms" if check_store.finite_number(elapsed) else "미관측"
        print(f'  {run.short_id} {header["at"]} by={header["by"]} cosave={header["cosave"]} '
              f'사건 {len(run.events)}건 · 첫·마지막 ms 차이 {span} · 저장 {len(run.saves)}회')
    if not runs:
        print("  선택된 실행 없음")


def report_saves(runs):
    saves = [save for run in runs for save in run.saves]
    print(f"  저장 {len(saves)}회")
    status = UNSEEN
    for key in ("saveUs", "writeUs"):
        values = [save[key] for save in saves if check_store.finite_number(save.get(key))
                  and math.copysign(1, save[key]) > 0]
        if values:
            print(f"  {key} 최대 {max(values):g} µs · 중앙값 {median(values):g} µs · 표본 {len(values)}건")
        else:
            print(f"  {key} 미관측")
        if key == "saveUs" and values:
            status = PASS if max(values) <= 1000 else ANOMALY
    return status


def report_menus(events, health):
    openings = Counter()
    closings = Counter()
    for event in events:
        if event["t"] == "menu":
            name, opening = event["d"].get("name"), event["d"].get("opening")
            if name in MENUS and type(opening) is bool:
                (openings if opening else closings)[name] += 1
    missing = []
    required_missing = False
    for name in MENUS:
        print(f"  {name} 열림 {openings[name]}회 · 닫힘 {closings[name]}회")
        directions = [label for counts, label in ((openings, "열림"), (closings, "닫힘")) if not counts[name]]
        if directions:
            optional = name in OPTIONAL_MENUS
            missing.append(f'{name} ({"/".join(directions)}){" (선택)" if optional else ""}')
            required_missing |= not optional
    print(f'  미관측 목록 — {", ".join(missing) or "없음"}')
    menu = as_object(as_object(health.get("perf")).get("menu"))
    p99, samples = menu.get("p99us"), menu.get("n")
    measured = check_store.finite_number(p99) and p99 >= 0
    value = f"{p99:g} µs" if measured else UNSEEN
    count = f", n={samples}" if check_store.number(samples, 0) else ""
    print(f"  menu p99 {value} (마지막 프로세스, 기준 ≤ 20 µs{count})")
    if measured and check_store.number(samples, 0) and samples < 100:
        print("  표본이 100개 미만이면 p99는 최댓값과 같아, 느린 사건 하나로도 기준을 넘는다")
    if measured and p99 > 20:
        return ANOMALY
    return PASS if measured and not required_missing else UNSEEN


def map_open(event):
    return (event["t"] == "menu" and event["d"].get("name") == MAP
            and event["d"].get("opening") is True)


def walking_move(window):
    closed = False
    move = None
    for event in window:
        if move is not None and event["ms"] > move["ms"] + TRAVEL_WINDOW_MS:
            break
        kind = event["t"]
        if kind == "fastTravel":
            return None
        if kind == "menu":
            if event["d"].get("name") == LOADING:
                return None
            if event["d"].get("opening") is False:
                closed = True
        if closed and move is None and kind in WALK_EVENTS:
            move = event
    return move


def report_travel(runs):
    travelled = with_origin = walks = 0
    for run in runs:
        timeline = [event for event in run.events if event["t"] in (*WALK_EVENTS, "fastTravel")
                    or event["t"] == "menu" and event["d"].get("name") in (MAP, LOADING)]
        start = None
        map_indices = []
        for index, event in enumerate(timeline):
            if map_open(event):
                start = index
                map_indices.append(index)
            if event["t"] != "fastTravel":
                continue
            travelled += 1
            data = event["d"]
            origin = data.get("from")
            origin_present = isinstance(origin, dict)
            with_origin += origin_present
            print(f'  {event_id(run, event)} fastTravel hours={display(data.get("hours"))} '
                  f'from={display(origin) if origin_present else "없음"}')
            if start is None:
                print(f"    직전 {MAP} 열림 미관측")
            for nearby_index in range(start if start is not None else index, len(timeline)):
                nearby = timeline[nearby_index]
                if nearby["ms"] > event["ms"] + TRAVEL_WINDOW_MS:
                    break
                kind = nearby["t"]
                if kind != "fastTravel" or nearby is event:
                    print(f'    seq={nearby["seq"]} {nearby["ms"]:g} ms {kind} {display(nearby["d"])}')
        for start, stop in zip(map_indices, [*map_indices[1:], len(timeline)]):
            move = walking_move(timeline[start + 1:stop])
            if move is not None:
                walks += 1
                print(f'  {event_id(run, timeline[start])}→{move["seq"]} {move["t"]} · 낡은 출발지 없음')
    print(f"  fastTravel {travelled}건 · from 있음 {with_origin}건")
    if not walks:
        print("  지도 닫은 뒤 일반 이동 대조 미관측")
    if with_origin:
        return PASS
    return ANOMALY if travelled else UNSEEN


def quest_matches(stage, journal):
    key = as_object(stage.get("quest")).get("key")
    return (isinstance(key, str) and bool(key) and key == as_object(journal.get("quest")).get("key")
            and all(type(stage.get(field)) is int and type(journal.get(field)) is int
                    and stage[field] == journal[field] for field in ("stage", "item")))


def report_quests(runs, health):
    journals = instances = mismatches = 0
    for run in runs:
        supplements = defaultdict(list)
        for event in run.events:
            if event["t"] in check_store.QUEST_SUPPLEMENT_SOURCES and check_store.number(event.get("ref"), 1):
                supplements[event["t"], event["ref"]].append(event)
        for event in run.events:
            kind, data = event["t"], event["d"]
            if kind == "quest.stage":
                print(f'  {event_id(run, event)} {kind} {display(data.get("quest"))} stage={display(data.get("stage"))} '
                      f'item={display(data.get("item"))}')
                linked = supplements["quest.journal", event["seq"]]
                if not linked:
                    print("    quest.journal 미관측")
                for journal in linked:
                    body = journal["d"]
                    matched = journal["seq"] > event["seq"] and quest_matches(data, body)
                    journals += matched
                    mismatches += not matched
                    text = body.get("text")
                    preview = " ".join(text.split()) if isinstance(text, str) else ""
                    if len(preview) > 80:
                        preview = preview[:80] + "…"
                    result = "일치" if matched else "이상 (ref 또는 퀘스트·stage·item 불일치)"
                    print(f'    quest.journal seq={journal["seq"]} {result} · {display(preview)}')
            if kind == "quest.objective" and isinstance(data.get("text"), str) and "<" in data["text"]:
                print(f'  {event_id(run, event)} {kind} {display(data.get("quest"))} · {display(data["text"])}')
                linked = supplements["quest.instance", event["seq"]]
                if not linked:
                    print("    quest.instance 미관측")
                for instance in linked:
                    body = instance["d"]
                    aliases = [{key: entry.get(key) for key in ("aliasName", "name")}
                               for entry in objects(body.get("aliases"))]
                    globals_ = [{key: entry.get(key) for key in ("editorId", "value")}
                                for entry in objects(body.get("globals"))]
                    named = any(isinstance(alias["aliasName"], str) and alias["aliasName"] for alias in aliases)
                    instances += instance["seq"] > event["seq"] and named
                    print(f'    quest.instance seq={instance["seq"]} aliases={display(aliases)} '
                          f'globals={display(globals_)}')
    print(f"  일치하는 저널 {journals}건 · 이름 있는 별칭을 담은 인스턴스 {instances}건")
    metrics = ("journalMismatch", "journalEmpty", "questTextMissing", "journalDropped")
    print("  health.json — " + " · ".join(f"{key}={health.get(key, UNSEEN)}" for key in metrics))
    if journals and instances:
        return PASS
    return ANOMALY if mismatches else UNSEEN


def report_scene(events):
    changes = [event for event in events if event["d"].get("baseline") is False]
    times = [event["d"].get("deltaHours") for event in changes if event["t"] == "world.time"]
    weather = [f'{display(event["d"].get("previous"))} → {display(event["d"].get("weather"))}'
               for event in changes if event["t"] == "weather"]
    player = Counter(str(event["d"].get("what", "미상")) for event in changes if event["t"] == "player.state")
    equips = Counter()
    actors = {}
    for event in changes:
        if event["t"] == "equip.snapshot":
            actor = as_object(event["d"].get("actor"))
            key = str(actor.get("key") or "미상")
            equips[key] += 1
            if actor.get("name"):
                actors[key] = display(actor["name"])
    print(f"  world.time 변화 {len(times)}건 · deltaHours={display(times)}")
    print(f'  weather 변화 {len(weather)}건 · {", ".join(weather) or "없음"}')
    print(f"  player.state 변화 — {counts_text(player)}")
    print(f'  equip.snapshot 플레이어 재스냅숏 {equips["player"]}건')
    companions = {f"{actors[key]} ({key})" if key in actors else key: count
                  for key, count in equips.items() if key not in ("player", "미상")}
    print(f"  equip.snapshot 동료 재스냅숏 — {counts_text(companions)}")
    if equips["미상"]:
        print(f'  equip.snapshot actor 미상 재스냅숏 {equips["미상"]}건')
    return PASS if times and player and equips["player"] else UNSEEN


def report_external(events, health):
    kinds = Counter(str(event["d"].get("kind", "미상")) for event in events if event["t"] == "external")
    print(f"  external {sum(kinds.values())}건 · kind별 {counts_text(kinds)}")
    rejected = health.get("externalRejected")
    print(f"  health.json externalRejected — {display(rejected) if rejected is not None else UNSEEN}")
    return PASS if kinds else UNSEEN


def report_a4(runs, events):
    starts = [run for run in runs if run.header["by"] in ("newGame", "coc")]
    print(f"  newGame·coc 실행 {len(starts)}건")
    for run in starts:
        print(f'    {run.short_id} {run.header["at"]} by={run.header["by"]}')
    counts = Counter(event["t"] for event in events)
    kinds = ("discovered", "cleared", "level", "soul", "skill", "craft")
    print(f"  1-1 미관측 종류(참고, 판정에 쓰지 않음) — {counts_text({kind: counts[kind] for kind in kinds})}")
    return PASS if starts else UNSEEN


def report_diagnostics(runs, health):
    print("\ngap과 health.json")
    rows, dropped, kinds = Counter(), Counter(), Counter()
    for run in runs:
        for gap in run.gaps:
            reason = str(gap.get("reason", "queue"))
            rows[reason] += 1
            for kind, count in as_object(gap.get("n")).items():
                if check_store.number(count, 1):
                    kinds[kind] += count
                    dropped[reason] += count
    for reason in dict.fromkeys(("queue", "budget", "oversize", *rows)):
        print(f"  {reason} gap {rows[reason]}줄 · 누락 사건 {dropped[reason]}건")
    print(f"  gap kind별 합계 — {counts_text(kinds)}")
    print("  health.json은 마지막 프로세스의 누적 값만 담습니다.")
    if health is None:
        print("  health.json 미관측")
    elif "journalEmpty" not in health:
        print("  검토 반영 전 빌드의 health.json")


@dataclass
class StageResult:
    start: datetime
    end: datetime
    fields: dict


def autotest_stages(args):
    claimed = defaultdict(list)
    for line in args.autotest.read_text(encoding="utf-8").splitlines():
        columns = line.split("\t")
        if len(columns) < 5:
            continue
        at, pid, run_id, stage, status, *fields = columns
        if ((args.pid is not None and str(args.pid) != pid)
                or (args.run_id is not None and args.run_id != run_id)):
            continue
        try:
            at = timestamp(at)
        except ValueError:
            continue
        if args.process_start <= at <= args.process_end:
            values = dict(item.split("=", 1) for item in fields)
            claimed[(pid, run_id)].append((at, stage, status, values))

    matches = [(identity, rows) for identity, rows in claimed.items()
               if any(stage == "marker" and result == "ok" and fields.get("mode") == args.mode
                      for _, stage, result, fields in rows)]
    if len(matches) != 1:
        reasons = [fields.get("reason", stage) for rows in claimed.values()
                   for _, stage, result, fields in rows if result == "fail"]
        raise ValueError(f"점유한 시험 회차 {len(matches)}건. {' · '.join(reasons)}")
    (pid, run_id), rows = matches[0]
    print(f"자동 시험 {args.mode} · PID {pid} · run_id {run_id}")
    for _, stage, result, fields in rows:
        if result == "fail":
            raise ValueError(f'{stage} 실패 — {fields.get("reason", "사유 없음")}')

    expected = [("marker", "ok")]
    for stage in AUTOTEST_STAGES[args.mode]:
        expected.extend(((stage, "start"), (stage, "ok")))
    expected.append(("quit", "ok"))
    # "wait" rows are diagnostics written while a step waits for its condition.
    rows = [row for row in rows if row[1] != "G2.wait" and row[2] != "wait"]
    if [(stage, result) for _, stage, result, _ in rows] != expected:
        raise ValueError("단계 로그의 시작·완료·종료 순서가 일치하지 않습니다")
    if any(left[0] > right[0] for left, right in zip(rows, rows[1:])):
        raise ValueError("단계 로그의 UTC 시각이 역순입니다")
    stages = {begin[1]: StageResult(begin[0], end[0], end[3])
              for begin, end in zip(rows[1:-1:2], rows[2:-1:2])}
    return stages, rows[0][3]


def autotest_runs(args):
    try:
        check_store.read_store(args.store)
    except (OSError, ValueError, RecursionError) as error:
        print(f"저장소 경고 — {error}", flush=True)
    runs = []
    for path in sorted(args.store.glob("runs/*/*.jsonl")):
        try:
            with path.open("rb") as source:
                # Read the timestamp before the CRC check to identify a damaged selected run.
                row = as_object(check_store.json_value(source.readline().decode("utf-8")))
                at = timestamp(row["at"])
        except (OSError, ValueError, KeyError, TypeError, AttributeError, RecursionError) as error:
            print(f"실행 머리 확인 불가 — {path.name} — {error}")
            continue
        if not args.process_start <= at <= args.process_end:
            continue
        if check_store.read_run(path) is None:
            raise ValueError(f"선택 실행에 완전한 머리가 없습니다 — {path.name}")
        run = RecordedRun(row)
        with path.open("rb") as source:
            next(source)
            for raw in source:
                if not raw.endswith(b"\n"):
                    break
                record = check_store.checked_line(raw)
                target = {"ev": run.events, "save": run.saves, "gap": run.gaps}.get(record["k"])
                if target is not None:
                    target.append(record)
        runs.append(run)
    return runs


def form_key(value):
    return as_object(value).get("key")


def ordered(values, expected):
    values = iter(values)
    return all(any(value == item for value in values) for item in expected)


def with_type(events, kind):
    return (event for event in events if event["t"] == kind)


def stage_timeline(run, stages):
    # Recorder ms starts at DLL initialization. The shared Console events provide the UTC offset.
    console = [event for event in with_type(run.events, "menu") if event["d"].get("name") == "Console"]
    fields = stages["G2"].fields
    if len(console) != 2 or console[0]["d"].get("opening") is not True or console[1]["d"].get("opening") is not False:
        return None
    try:
        opened, closed = (timestamp(fields[key]) for key in ("console_opened", "console_closed"))
        first = opened - timedelta(milliseconds=console[0]["ms"])
        second = closed - timedelta(milliseconds=console[1]["ms"])
    except (KeyError, OverflowError, ValueError):
        return None
    if not stages["G2"].start < opened < closed < stages["G2"].end or abs(first - second) > timedelta(milliseconds=30):
        return None
    anchor = first + (second - first) / 2

    def during(stage, kind=None, *, through=False):
        span = stages[stage]
        lo = (span.start - anchor).total_seconds() * 1000
        hi = (span.end - anchor).total_seconds() * 1000
        return [row for row in run.events if (through or row["ms"] >= lo) and row["ms"] <= hi
                and (kind is None or row["t"] == kind)]

    return during


def autotest_health(args, threshold):
    return read_health(args.store, accept_mtime=lambda at: args.process_start <= at <= args.process_end and at > threshold)


def save_pair(directory, slot):
    return all(any(path.is_file() and path.stem.casefold() == slot.casefold()
                   and path.suffix.casefold() == suffix for path in directory.iterdir())
               for suffix in (".ess", ".skse"))


def place_keys(data, location="location"):
    return tuple(form_key(data.get(key)) for key in (location, "cell", "worldspace"))


def autotest_travel(during, stages, result):
    first_arrival = None
    for stage, destination, location in (("G6a", "Whiterun", "Skyrim.esm:18A56"),
                                         ("G6b", "Riverwood", "Skyrim.esm:13163")):
        fields = stages[stage].fields
        expected = tuple(fields.get(key) for key in ("location", "cell", "worldspace"))
        closed = timestamp(fields["map_closed"])
        arrived = timestamp(fields["arrived"])
        timing = stages[stage].start <= closed < arrived <= stages[stage].end
        rows = during(stage)
        moves = list(with_type(rows, "fastTravel"))
        loading_open = next((i for i, row in enumerate(rows) if row["t"] == "menu"
                             and row["d"].get("name") == LOADING and row["d"].get("opening") is True), len(rows))
        after_open = rows[loading_open + 1:]
        loading_close = next((i for i, row in enumerate(after_open) if row["t"] == "menu"
                              and row["d"].get("name") == LOADING and row["d"].get("opening") is False), len(after_open))
        # The arrival location can precede TESFastTravelEndEvent.
        arrival = any(form_key(row["d"].get("new")) == location for row in with_type(after_open, "location"))
        cell = any(place_keys(row["d"])[1:] == expected[1:]
                   for row in with_type(after_open[loading_close + 1:], "cell"))
        reached = (timing and fields.get("destination") == destination and expected[0] == location
                   and all(key and key != "null" for key in expected[1:]) and len(moves) == 1 and arrival and cell)
        result(f"{stage} 도착", reached)

        loading = fields.get("loading_open")
        delta = ((timestamp(loading) - closed).total_seconds()
                 if loading and loading != "unobserved" else None)
        if delta is not None and (delta < 0 or timestamp(loading) > arrived):
            delta = None
        move = moves[0]["d"] if len(moves) == 1 else {}
        if stage == "G6a":
            result("G6a 낡은 출발지", reached and delta is not None and delta >= 2.5 and "from" not in move)
            if reached:
                first_arrival = expected
        else:
            result("G6b 지도 출발지",
                   place_keys(as_object(move.get("from"))) == first_arrival
                   if reached and first_arrival and delta is not None and delta <= 1 else None)


def autotest_game(args, run, stages, marker, result):
    health = autotest_health(args, stages["G7"].end)
    perf = as_object(as_object((health or {}).get("perf")).get("menu"))
    print(f'menu p99 {perf.get("p99us", UNSEEN)} µs · 표본 {perf.get("n", UNSEEN)}')
    out_save = marker.get("out_save", "")
    # Recorder::SaveName applies KeyText, which percent-encodes literal percent signs.
    recorded_name = out_save.replace("%", "%25").casefold()
    saves = [row for row in run.saves if row["name"].casefold() == recorded_name]
    result("지정 슬롯 저장", bool(out_save) and stages["G7"].fields.get("out_save") == out_save
           and len(saves) == 1 and check_store.finite_number(saves[0].get("saveUs"))
           and 0 <= saves[0]["saveUs"] <= 1000 and save_pair(args.saves, out_save))

    during = stage_timeline(run, stages)
    if during is None:
        result("단계와 기록 시각 대조", None)
        return
    baseline = during("G1", through=True)
    required = ("baseline", "world.time", "weather", "player.state", "equip.snapshot")
    player_base = [row["d"].get("name") for row in with_type(baseline, "baseline")]
    result("G1 기준선", len(player_base) == 1 and bool(player_base[0])
           and all(any(row["t"] == kind and (kind == "baseline" or row["d"].get("baseline") is True)
                       for row in baseline) for kind in required))

    menus = [row["d"] for row in during("G2", "menu") if type(row["d"].get("opening")) is bool]
    result("G2 메뉴", all(ordered((row.get("opening") for row in menus if row.get("name") == menu), [True, False])
                         for menu in ("Console", MAP, "ContainerMenu", "Lockpicking Menu")))

    scene = during("G3")
    fields = stages["G3"].fields
    result("G3 시각", any(check_store.finite_number(row["d"].get("deltaHours"))
                          and 1.9 <= row["d"]["deltaHours"] <= 2.1 for row in with_type(scene, "world.time")))
    start, a, b = (fields.get(key) for key in ("weather_start", "weather_a", "weather_b"))
    result("G3 날씨", bool(start) and start != a and {a, b} == {"Skyrim.esm:81A", "Skyrim.esm:C8220"}
           and ordered(((row["d"].get("previous"), row["d"].get("weather"))
                        for row in with_type(scene, "weather")), [(start, a), (a, b)]))
    states = [row["d"] for row in with_type(scene, "player.state") if type(row["d"].get("value")) is bool]
    result("G3 무적", ordered((row.get("value") for row in states if row.get("what") == "godMode"), [True, False]))
    result("G3 웅크림", any(row.get("what") == "sneaking" and row.get("value") is True for row in states)
           if fields.get("sneaking_before") == "false" else None)
    sword = "Skyrim.esm:12EB7"
    released = fields.get("released_hand")
    equipment = [row["d"] for row in with_type(scene, "equip.snapshot") if form_key(row["d"].get("actor")) == "player"]
    hands = (None if row["rightHand"] is None else form_key(row["rightHand"]) or ""
             for row in equipment if "rightHand" in row)
    result("G3 장비", released in ("null", "Skyrim.esm:1F4")
           and any(form_key(row["d"].get("actor")) == "player" and form_key(row["d"].get("rightHand")) == sword
                         for row in with_type(baseline, "equip.snapshot"))
           and ordered(hands, [None if released == "null" else released, sword]))

    quest_events = during("G4")
    quest = "TulliusNovelistTest.esp:802"
    name = player_base[0] if len(player_base) == 1 else None
    stages10 = {row["seq"] for row in with_type(quest_events, "quest.stage")
                if form_key(row["d"].get("quest")) == quest and row["d"].get("stage") == 10}
    objectives10 = {row["seq"] for row in with_type(quest_events, "quest.objective")
                    if form_key(row["d"].get("quest")) == quest and row["d"].get("index") == 10}
    result("G4 퀘스트 저널", name and any(
        row.get("ref") in stages10 and form_key(row["d"].get("quest")) == quest
        and row["d"].get("text") == f"TN autotest journal for {name}."
        for row in with_type(quest_events, "quest.journal")))
    result("G4 퀘스트 별칭", name and any(
        row.get("ref") in objectives10 and form_key(row["d"].get("quest")) == quest
        and any(alias.get("aliasName") == "Hero" and alias.get("name") == name for alias in objects(row["d"].get("aliases")))
        for row in with_type(quest_events, "quest.instance")))

    externals = [row["d"] for row in during("G5", "external")]
    ids = [(row.get("occurrenceId"), row.get("text")) for row in externals]
    good = [(key[:-3], text) for key, text in ids if isinstance(key, str) and key.startswith("tn-test-") and key.endswith("-ok")]
    cases = [key[:-5] for key, _ in ids if isinstance(key, str) and key.endswith("-case")]
    oversize = [row["n"] for row in run.gaps if row.get("reason") == "oversize"]
    result("G5 외부 사건", len(ids) == 2 and len(good) == len(cases) == 1 and good[0] == (cases[0], "시험 사건")
           and oversize == [{"external": 1}]
           and not any(str(row["d"].get("occurrenceId", "")).endswith("-other") for row in with_type(run.events, "external")))
    result("G5 거부 카운터", as_object(health.get("externalRejected")) == {
        "oversize": 1, "badJson": 2, "badVersion": 2, "badSchema": 2
    } if health is not None else None)

    autotest_travel(during, stages, result)


def report_autotest(args):
    statuses = []

    def result(label, outcome):
        status = UNAVAILABLE if outcome is None else PASS if outcome else ANOMALY
        print(f"{label} | {status}")
        statuses.append(status)

    try:
        stages, marker = autotest_stages(args)
        runs = autotest_runs(args)
        result("프로세스 실행 수", bool(runs) if args.mode == "prepare" else len(runs) == 1)
        if not runs or (args.mode != "prepare" and len(runs) != 1):
            return 1
        step = "C1" if args.mode == "coc" else "load"
        span = stages[step]
        for run in runs:
            if not span.start <= timestamp(run.header["at"]) <= span.end + timedelta(seconds=10):
                raise ValueError(f'기록기 실행 머리 시각이 {step} 구간 밖입니다 — {run.header["at"]}')
        result("queue gap", not any(row.get("reason", "queue") == "queue" for run in runs for row in run.gaps))
        if args.mode == "game":
            result("실행 시작 유형", runs[0].header["by"] == "load")
            autotest_game(args, runs[0], stages, marker, result)
        elif args.mode == "coc":
            run = runs[0]
            result("coc QASmoke", run.header["by"] == "coc" and
                   any(form_key(row["d"].get("cell")) == "Skyrim.esm:32AE7" for row in with_type(run.events, "baseline")))
            result("coc health.json 갱신", True if autotest_health(args, stages["C1"].end) is not None else None)
        else:
            fields = stages["P1"].fields
            location = fields.get("location")
            reached = False
            for run in runs:
                baseline = next(with_type(run.events, "baseline"), None)
                if baseline and run.header["by"] == "load":
                    moves = list(with_type(run.events, "location"))
                    observed = form_key(moves[-1]["d"].get("new") if moves else baseline["d"].get("location"))
                    reached |= bool(location and observed == location)
            result("prepare 리버우드", fields.get("destination") == "Riverwood" and reached)
            result("prepare 기준 세이브", marker.get("out_save") == BASE_SAVE
                   and stages["P2"].fields.get("out_save") == BASE_SAVE and save_pair(args.saves, BASE_SAVE))
    except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
        print(f"자동 시험 판정 실패 — {error}")
        return 1
    print(f"통과 {statuses.count(PASS)} · 이상 {statuses.count(ANOMALY)} · 판정 불가 {statuses.count(UNAVAILABLE)}")
    return int(any(status != PASS for status in statuses))


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 4096))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("store", type=Path, metavar="저장소")
    parser.add_argument("--since", type=since_arg, metavar="ISO", help="이 시각 이후에 시작한 실행 (경계 포함)")
    parser.add_argument("--runs", type=run_id_arg, nargs="+", action="extend", metavar="runId",
                        help="보고할 실행의 전체 runId")
    parser.add_argument("--autotest", type=Path, metavar="단계로그")
    parser.add_argument("--mode", choices=AUTOTEST_STAGES)
    parser.add_argument("--process-start", type=since_arg)
    parser.add_argument("--process-end", type=since_arg)
    parser.add_argument("--saves", type=Path)
    parser.add_argument("--pid", type=int)
    parser.add_argument("--run-id", type=run_id_arg)
    args = parser.parse_args()
    if args.autotest is not None:
        if not (args.mode and args.process_start and args.process_end and args.process_start < args.process_end):
            parser.error("--autotest에는 --mode와 유효한 --process-start/--process-end가 필요합니다")
        if args.mode != "coc" and args.saves is None:
            parser.error("game·prepare 판정에는 --saves가 필요합니다")
        return report_autotest(args)
    damaged = False
    try:
        checked = check_store.read_store(args.store)
        print(f"저장소 OK — 전체 실행 {len(checked)}건", flush=True)
        del checked
    except (OSError, ValueError, RecursionError) as error:
        damaged = True
        print(f"저장소 손상 — {error}", flush=True)

    runs = list(read_runs(args))
    events = [event for run in runs for event in run.events]
    report_runs(runs)
    health = read_health(args.store)
    diagnostics = health if health is not None else {}
    results = {}
    for label, report, inputs in (
        ("A3-① 저장", report_saves, (runs,)),
        ("A3-② 메뉴", report_menus, (events, diagnostics)),
        ("A3-③ 빠른 이동", report_travel, (runs,)),
        ("A3-④ 퀘스트", report_quests, (runs, diagnostics)),
        ("A3-⑤ 장면", report_scene, (events,)),
        ("A3-⑥ 외부 사건", report_external, (events, diagnostics)),
        ("A4", report_a4, (runs, events)),
    ):
        print(f"\n{label}")
        results[label] = report(*inputs)
    report_diagnostics(runs, health)
    print("\n항목별 요약")
    print("항목 | 결과")
    for label, result in results.items():
        print(f"{label} | {result}")
    return int(damaged)


if __name__ == "__main__":
    sys.exit(main())
