"""기록기 1-2a 실기 점검 결과를 저장소에서 읽습니다."""
import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from datetime import datetime, timezone
import json
import math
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


def read_health(root):
    try:
        health = check_store.json_value((root / "health.json").read_text(encoding="utf-8"))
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


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 4096))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("store", type=Path, metavar="저장소")
    parser.add_argument("--since", type=since_arg, metavar="ISO", help="이 시각 이후에 시작한 실행 (경계 포함)")
    parser.add_argument("--runs", type=run_id_arg, nargs="+", action="extend", metavar="runId",
                        help="보고할 실행의 전체 runId")
    args = parser.parse_args()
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
