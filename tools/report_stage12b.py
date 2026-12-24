"""기록기 1-2b의 B2 실기 기록을 사건과 진단 파일에서 대조합니다."""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict, deque
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
import json
import math
from pathlib import Path
import re
import sys
from urllib.parse import unquote

# Keep sibling imports available with python -I.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_store
from report_stage12a import ANOMALY, PASS, UNAVAILABLE, UNSEEN, run_id_arg, since_arg, timestamp


COMBAT, EFFECTS, ANIM, LIFE, HEALTH = "① 전투·피해", "② 효과", "③ 애니메이션", "④ 생존·생활", "⑤ health.json"
DOT_WINDOW_MS = 5000
DOT_TICK_FLOOR = -0.5
# The recorder folds a stream after 100 ms. The margin covers timing differences in the recorded rows.
DOT_STREAM_GAP_MS = 75
DOT_STREAM_SIZE_RATIO = 2
DOT_STREAM_LIMIT_MS = 250
PARRY_WINDOW_MS = 50
SEARCH_END_MS = 5  # An enemy that gives up writes state 2 and 1 in one frame: at most 0.75 ms apart in the stored runs, other pairs 15 ms or more.
SNEAK_POLL_MS = 750  # The recorder samples sneaking every 500 ms on a 250 ms tick and writes only changes.
STRIKE_JOIN_MS = 100  # The player's opening strike can be written after the combat row: at most 33 ms later in the stored runs.
FOUND_ATTACK_MS = 10_000
STAT_JOIN_MS = 100
CRISIS_BANDS = (50, 25, 10)
EFFECT_WINDOW_MS = 2000
EFFECT_REPEAT_ANOMALY_MS = 1900
EFFECT_WINDOW_LIMIT = 4096
ENEMY_LIMIT = 32
ANIM_TAG_BYTES = 128
DOT_EFFECT_LIMIT = 8
LOG_REPORT_DELAY_MS = 1000
LOG_BOUNDARY = timedelta(milliseconds=250)
UTC_PRECISION_MS = 1
UTC_PRECISION = timedelta(milliseconds=UTC_PRECISION_MS)
TRACE_START_LIMIT = timedelta(seconds=1)
HEALTH_WRITE_INTERVAL = timedelta(seconds=62)  # 60 s refresh plus the writer's 2 s flush.
STAT_NAMES = {"lock.picked": "Locks Picked", "pickpocket": "Pockets Picked"}
EFFECT_GROUPS = {
    "detrimental": ("detrimental",),
    "restore": ("restore",),
    "아키타입": ("invisibility", "werewolf", "vampireLord", "etherealize"),
    "buff": ("buff",),
}
EFFECT_CLASSES = {name for names in EFFECT_GROUPS.values() for name in names}
FORM_ID = re.compile(r"[0-9A-F]{8}")
DYNAMIC_KEY = re.compile(r"(?:ref=)?dyn:([0-9A-Fa-f]{8})(?:;base=.*)?")
ACTOR_REF_KEY = re.compile(r"ref=[^;]+;base=[^;]+")
RAW_ADDRESS = re.compile(r"0x[0-9a-fA-F]+")
UNARMED_KEY = re.compile(r"(?:skyrim\.esm:|id:)0*1f4", re.IGNORECASE | re.ASCII)
LIMIT_MESSAGE = re.compile(r"Animation enemy graph limit reached \(max=(\d+), occurrences=(\d+)\)")
START_MESSAGE = re.compile(r"TulliusNovelist (\S+) runtime (\S+) enabled=(true|false)")
ASCII_LOWER = str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz")


def text_value(value):
    return isinstance(value, str)


def nonempty_text(value):
    return text_value(value) and bool(value)


def entity(value):
    return (isinstance(value, dict) and nonempty_text(value.get("key"))
            and text_value(value.get("name")))


def nullable_entity(value):
    return value is None or entity(value)


def signed(value):
    return type(value) is int


def boolean(value):
    return type(value) is bool


def true_flag(value):
    return value is True


def nullable_number(value):
    return value is None or check_store.finite_number(value)


def nonnegative_number(value):
    return check_store.finite_number(value) and value >= 0


def one_of(*choices):
    return lambda value: value in choices


def enum(*choices):
    return lambda value: signed(value) and value in choices


def enemy_id(value):
    return text_value(value) and FORM_ID.fullmatch(value) is not None


def anim_tag(value):
    return nonempty_text(value) and len(value.encode("utf-8", errors="surrogatepass")) <= ANIM_TAG_BYTES


def raw_address(value):
    return text_value(value) and RAW_ADDRESS.fullmatch(value) is not None


def form_id(value):
    return check_store.number(value, 1) and value <= 0xFFFFFFFF


def stats(value):
    return isinstance(value, dict) and all(nonempty_text(name) and signed(count) for name, count in value.items())


DOT_EFFECT_FIELDS = {
    "effect": entity, "spell": nullable_entity, "archetype": signed,
    "magnitude": lambda value: check_store.finite_number(value) and value != 0,
    "detrimental": boolean, "inactive": lambda value: value is False,
    "elapsed": nullable_number, "duration": nullable_number,
}


def field_errors(data, fields, *, optional=False):
    for name, valid in fields.items():
        if name not in data:
            if not optional:
                yield f"d.{name} 누락"
        elif not valid(data[name]):
            yield f"d.{name} 형식·값 오류"


def health_effects(value):
    return (isinstance(value, list) and len(value) <= DOT_EFFECT_LIMIT
            and all(isinstance(entry, dict) and not list(field_errors(entry, DOT_EFFECT_FIELDS))
                    for entry in value))


@dataclass(frozen=True)
class Schema:
    area: str
    priority: str
    required: dict = field(default_factory=dict)
    optional: dict = field(default_factory=dict)
    # EVENTS.md 4–8: unresolved references and numeric IDs have distinct keys.
    pointers: tuple = ()
    numeric_forms: tuple = ()


SCHEMAS = {
    "damage": Schema(COMBAT, "detail",
                     {"target": entity, "attacker": nullable_entity, "reported": nullable_number,
                      "hpAfter": nullable_number, "hpMax": nullable_number},
                     {"bigHit": true_flag, "ignored": true_flag, "attackerUnverified": true_flag}),
    "damage.dot": Schema(COMBAT, "detail",
                         {"target": nullable_entity, "attacker": nullable_entity,
                          "ticks": lambda value: check_store.number(value, 1), "total": check_store.finite_number,
                          "minHpAfter": check_store.finite_number, "hpMax": check_store.finite_number},
                         {"healthEffects": health_effects, "healthEffectsTruncated": true_flag,
                          "partial": true_flag}),
    "crisis": Schema(COMBAT, "critical",
                     {"band": enum(*CRISIS_BANDS), "hpAfter": check_store.finite_number,
                      "hpMax": check_store.finite_number, "attacker": nullable_entity}),
    "hit": Schema(COMBAT, "detail", dict.fromkeys(("power", "sneak", "bash", "blocked"), boolean),
                  {"modHit": true_flag, "modPlugin": nonempty_text}, ("target", "cause"), ("source", "projectile")),
    "parry": Schema(COMBAT, "normal", {"sourceId": form_id},
                    {"grade": one_of("perfect", "normal"), "shield": boolean, "who": one_of("player", "npc")},
                    ("target",)),
    "crit": Schema(COMBAT, "critical", {"aggressor": entity, "sneakHit": boolean}, pointers=("weapon",)),
    "disarm": Schema(COMBAT, "critical", pointers=("source", "target")),
    "kill": Schema(COMBAT, "critical", pointers=("killer", "victim")),
    "bowShot": Schema(COMBAT, "detail", {"fullDraw": boolean}, numeric_forms=("weapon", "ammo")),
    "action": Schema(COMBAT, "detail", {"actor": entity, "type": enum(*range(8)), "slot": enum(0, 1, 2)},
                     pointers=("source",)),
    "spell.cast": Schema(COMBAT, "detail", {"caster": entity}, numeric_forms=("spell",)),
    "shout": Schema(COMBAT, "normal", pointers=("shout",)),
    "soul.trap": Schema(COMBAT, "normal", pointers=("trapper", "target")),
    "effect": Schema(EFFECTS, "detail", {"effect": entity, "classification": one_of(*EFFECT_CLASSES)},
                     pointers=("target", "caster")),
    "anim": Schema(ANIM, "detail",
                   {"id": lambda value: value == "player" or enemy_id(value),
                    "tag": anim_tag, "lagMs": nonnegative_number}),
    "anim.actor": Schema(ANIM, "detail", {"id": enemy_id, "actor": entity}),
    "item": Schema(LIFE, "normal", {"count": signed}, {"noise": true_flag}, numeric_forms=("item", "from", "to")),
    "consume": Schema(LIFE, "normal",
                      {"actor": entity, "item": entity, "kind": one_of("potion", "food", "poison"),
                       "hpPct": nullable_number, "mpPct": nullable_number, "spPct": nullable_number}),
    "poison.apply": Schema(LIFE, "normal"),
    "equip.combat": Schema(LIFE, "detail", {"actor": entity, "item": entity, "equipped": boolean}),
    "barter.merchant": Schema(LIFE, "normal", {"merchant": entity}),
    "activate": Schema(LIFE, "detail", {"sneaking": boolean}, pointers=("target",)),
    "lock": Schema(LIFE, "normal", {"target": entity, "locked": boolean}, {"level": signed}),
    "lock.picked": Schema(LIFE, "normal"),
    "pickpocket": Schema(LIFE, "normal", {"numItems": signed}),
    "chest": Schema(LIFE, "detail"),
    "furniture": Schema(LIFE, "detail", {"entering": boolean}, {"benchType": enum(*range(1, 8))},
                        ("furniture",)),
    "stat": Schema(LIFE, "normal", {"stat": nonempty_text, "value": signed}),
    "stat.baseline": Schema(LIFE, "normal", {"stats": stats}),
    "menu": Schema(LIFE, "low", {"name": nonempty_text, "opening": boolean}),
    "player.state": Schema(COMBAT, "normal",
                           {"what": one_of("sneaking", "mounted", "swimming", "killMove", "godMode"),
                            "value": boolean, "baseline": boolean}),
    "combat": Schema(COMBAT, "normal", {"state": enum(0, 1, 2)}, pointers=("actor", "target")),
}

EMPTY_PAYLOADS = {"poison.apply", "lock.picked", "chest"}
PARTICIPANT_PAIRS = {"hit": ("target", "cause"), "disarm": ("source", "target"), "kill": ("killer", "victim"),
                     "soul.trap": ("trapper", "target"), "effect": ("target", "caster")}
FORBIDDEN_RAW = {"barter.merchant": "merchantRaw", "lock": "targetRaw"}


def schema_errors(kind, row):
    schema = SCHEMAS[kind]
    data = row.get("d")
    priority = schema.priority
    if isinstance(data, dict):
        if kind == "damage" and data.get("bigHit") is True:
            priority = "critical"
        elif kind == "player.state" and data.get("what") in ("sneaking", "mounted", "swimming"):
            priority = "low"
    if row.get("c") != priority:
        yield f"c는 {priority}이어야 함"
    if not isinstance(data, dict):
        yield "d는 객체여야 함"
        return
    yield from field_errors(data, schema.required)
    yield from field_errors(data, schema.optional, optional=True)
    for names, suffix, fallback in ((schema.pointers, "Raw", raw_address), (schema.numeric_forms, "Id", form_id)):
        for name in names:
            alternate = name + suffix
            yield from field_errors(data, {name: entity, alternate: fallback}, optional=True)
            if name in data and alternate in data:
                yield f"d.{name}과 d.{alternate}가 함께 있음"
    if kind in EMPTY_PAYLOADS and data:
        yield "d는 빈 객체여야 함"
    if kind in PARTICIPANT_PAIRS and not any(entity(data.get(name)) for name in PARTICIPANT_PAIRS[kind]):
        yield "참여 개체가 하나 이상 필요함"
    if kind in FORBIDDEN_RAW and FORBIDDEN_RAW[kind] in data:
        yield f"d.{FORBIDDEN_RAW[kind]} 금지"
    yield from event_value_errors(kind, data)


def event_value_errors(kind, data):
    if kind == "damage":
        reported = data.get("reported")
        ratio = health_ratio(data)
        if ratio is not None and check_store.finite_number(reported) and DOT_TICK_FLOOR < reported < 0:
            yield "DoT 틱이 damage로 기록됨"
        if data.get("bigHit") is True and data.get("ignored") is True:
            yield "bigHit과 ignored가 함께 있음"
        if data.get("ignored") is True and (
            data.get("attacker") is not None or data.get("attackerUnverified") is True
            or ratio is None or not check_store.finite_number(reported)
        ):
            yield "ignored에는 공격자 없는 통지와 유효한 피해·체력 표본이 필요함"
        elif data.get("ignored") is True and data["hpAfter"] < data["hpMax"] - 0.01:
            yield "ignored의 hpAfter가 hpMax보다 0.01 넘게 낮음"
        if data.get("attackerUnverified") is True and data.get("attacker") is not None:
            yield "attackerUnverified이면 attacker는 null이어야 함"
        if data.get("bigHit") is True and (
            not check_store.finite_number(reported) or reported >= 0 or ratio is None
        ):
            yield "bigHit에는 음의 피해, 유한 체력, 양의 최대 체력이 필요함"
    elif kind == "damage.dot":
        ticks, total, maximum = (data.get(key) for key in ("ticks", "total", "hpMax"))
        if check_store.number(ticks, 1) and check_store.finite_number(total) and total >= 0:
            yield "total은 음수여야 함"
        if check_store.finite_number(maximum) and maximum <= 0:
            yield "hpMax는 양수여야 함"
        if entity(data.get("attacker")) and "healthEffects" in data:
            yield "확인된 공격자와 healthEffects가 함께 있음"
        effects = data.get("healthEffects")
        if data.get("healthEffectsTruncated") is True and (
            not isinstance(effects, list) or len(effects) != DOT_EFFECT_LIMIT
        ):
            yield "healthEffectsTruncated에는 효과 8개가 필요함"
        if data.get("target") is None and effects:
            yield "target이 null이면 healthEffects는 비어야 함"
    elif kind == "crisis":
        band, ratio = data.get("band"), health_ratio(data)
        if signed(band) and band in CRISIS_BANDS and (ratio is None or ratio >= band / 100):
            yield "체력 비율이 위기 단계 발동 조건을 충족하지 않음"
    elif kind == "hit" and ("modHit" in data) != ("modPlugin" in data):
        yield "modHit과 modPlugin은 함께 필요함"
    elif kind == "parry" and sum(name in data for name in ("grade", "shield", "who")) not in (0, 3):
        yield "grade, shield, who는 함께 필요함"
    elif kind == "anim.actor" and entity(data.get("actor")):
        dynamic = DYNAMIC_KEY.fullmatch(data["actor"]["key"])
        if dynamic and dynamic[1].upper() != data.get("id"):
            yield "actor의 dyn 런타임 ID가 d.id와 다름"
    elif kind == "item" and data.get("noise") is True and not entity(data.get("item")):
        yield "noise가 표시된 item은 개체여야 함"
    elif kind == "equip.combat":
        if entity(data.get("item")) and UNARMED_KEY.fullmatch(data["item"]["key"]):
            yield "Skyrim.esm의 맨손 0x1F4가 기록됨"
        if entity(data.get("actor")) and data["actor"]["key"] != "player":
            yield "전투 장비의 actor는 플레이어여야 함"
    elif kind == "lock" and data.get("locked") is True and "level" not in data:
        yield "잠긴 대상에 d.level 누락"
    elif kind in ("activate", "furniture"):
        name = "target" if kind == "activate" else "furniture"
        if name not in data and name + "Raw" not in data:
            yield f"d.{name} 또는 d.{name}Raw 누락"


def health_ratio(data):
    health, maximum = data.get("hpAfter"), data.get("hpMax")
    if check_store.finite_number(health) and check_store.finite_number(maximum) and maximum > 0:
        return health / maximum
    return None


def key(data, name):
    if entity(data.get(name)):
        return data[name]["key"]
    return data.get(name + "Raw")


def affected_checks(kind, row):
    """An invalid event can also invalidate a more specific observation."""
    yield kind
    data = row.get("d")
    if kind == "damage" and (row.get("c") == "critical" or isinstance(data, dict) and "bigHit" in data):
        yield "damage.bigHit"
    elif kind == "kill" or (kind == "player.state" and isinstance(data, dict) and data.get("what") == "killMove"):
        yield "kill.killMove"
    elif kind == "anim" and isinstance(data, dict):
        if data.get("id") == "player":
            yield "anim.player"
        elif enemy_id(data.get("id")):
            yield "anim.enemy"


@dataclass
class Event:
    run: str
    seq: int
    ms: float
    data: dict

    def ref(self, **details):
        return {"run": self.run, "seq": self.seq, **details}


@dataclass
class RecordedRun:
    header: dict
    started: datetime
    structure: check_store.Run
    path: Path
    cataloged: bool = False
    events: list = field(default_factory=list)
    gaps: Counter = field(default_factory=Counter)
    gap_rows: list = field(default_factory=list)
    trace_boundaries: list = field(default_factory=list)
    by_kind: dict = field(default_factory=lambda: defaultdict(list))

    @property
    def id(self):
        return self.structure.id


def eligible(header, args):
    if args.run and header["run"] not in args.run:
        return False
    version = header["plugin"].split(".")
    if len(version) != 3 or not all(part.isascii() and part.isdecimal() for part in version):
        return False
    return tuple(map(int, version)) >= (0, 3, 0)


def run_header(row, store_path=None):
    if row.get("k") != "run":
        raise check_store.Damage("실행 헤더 누락")
    structure = check_store.read_header(row)
    if store_path is not None and store_path.stem.rpartition("-")[2] != structure.id:
        raise check_store.Damage("파일 이름과 헤더의 실행 ID가 다름")
    return structure, timestamp(row["at"])


def read_run(path, args, starts):
    run = None
    selected = False
    with path.open("rb") as source:
        for line, raw in enumerate(source, 1):
            try:
                if not raw.endswith(b"\n"):
                    if run and run.structure.ended:
                        raise check_store.Damage("종료 줄 뒤에 불완전한 줄이 있음")
                    break
                row = check_store.checked_line(raw)
                if line == 1:
                    structure, started = run_header(row, path if args.store is not None else None)
                    starts.append((started, structure.id))
                    selected = eligible(row, args) and (args.since is None or started >= args.since)
                    if not selected and args.store is not None:
                        return None
                    run = RecordedRun(row, started, structure, path)
                    continue
                kind = row.get("t")
                check_payload = not isinstance(kind, str) or kind not in SCHEMAS
                check_store.add_row(run.structure, row, check_event_payload=check_payload)
                if row["k"] == "ev":
                    run.events.append(row)
                elif row["k"] == "gap":
                    run.gaps.update(row["n"])
                    run.gap_rows.append(row)
            except (ValueError, RecursionError, OverflowError) as error:
                raise check_store.Damage(f"{path.name} 줄 {line} · {error}") from error
    if run is None and args.run_file is not None:
        raise check_store.Damage(f"{path.name} · 비었거나 첫 줄이 불완전한 실행 파일")
    return run if selected else None


def store_paths(root):
    marker = check_store.json_value((root / "store.json").read_text(encoding="utf-8"))
    if not isinstance(marker, dict) or type(marker.get("schema")) is not int or marker["schema"] != 1:
        raise ValueError("지원하지 않는 저장소 스키마")
    return sorted(root.glob("runs/*/*.jsonl"))


def read_runs(args):
    errors = []
    starts = []
    paths = args.run_file
    catalog = set()
    incomplete_catalogs = set()
    if args.store is not None:
        try:
            paths = store_paths(args.store)
            catalog.update(path.absolute() for path in paths)
        except (OSError, ValueError, RecursionError) as error:
            return [], starts, [f"저장소를 읽을 수 없음 · {error}"], False
    else:
        explicit = {path.absolute() for path in paths}
        roots = {path.parent.parent.parent for path in explicit if path.parent.parent.name == "runs"}
        for root in roots:
            try:
                catalog.update(path.absolute() for path in store_paths(root))
            except (OSError, ValueError, RecursionError):
                continue
        for path in sorted(catalog - explicit):
            try:
                with path.open("rb") as source:
                    raw = source.readline()
                if not raw.endswith(b"\n"):
                    raise check_store.Damage("실행 헤더가 비었거나 불완전함")
                run, started = run_header(check_store.checked_line(raw), path)
                starts.append((started, run.id))
            except (OSError, ValueError, RecursionError):
                incomplete_catalogs.add(path.parents[2])
    runs = {}
    for path in paths:
        try:
            run = read_run(path, args, starts)
            if run is None:
                continue
            if run.id in runs:
                raise check_store.Damage(f"중복 실행 ID {run.id}")
            absolute = path.absolute()
            run.cataloged = absolute in catalog and absolute.parents[2] not in incomplete_catalogs
            runs[run.id] = run
        except (OSError, ValueError, RecursionError) as error:
            errors.append(str(error))
    unreadable = bool(errors)
    try:
        check_store.check_graph({run.id: run.structure for run in runs.values()})
    except check_store.Damage as error:
        errors.append(str(error))
    return sorted(runs.values(), key=lambda run: run.started), sorted(starts), errors, unreadable


@dataclass
class Finding:
    area: str
    item: str
    status: str
    count: int
    reason: str
    evidence: list


def observation(area, item, events, reason, *, status=None, evidence=None):
    if evidence is None:
        evidence = [event.ref() for event in events]
    return Finding(area, item, status or (PASS if events else UNSEEN), len(events), reason, evidence)


def validate_events(runs):
    invalid = defaultdict(list)
    for run in runs:
        for row in run.events:
            kind = row["t"]
            if kind not in SCHEMAS:
                continue
            event = Event(run.id, row["seq"], row["ms"], row.get("d"))
            errors = list(schema_errors(kind, row))
            if errors:
                evidence = event.ref(reason=" · ".join(errors))
                for item in affected_checks(kind, row):
                    invalid[item].append(evidence)
            else:
                run.by_kind[kind].append(event)
    return invalid


def events_of(runs, kind):
    return [event for run in runs for event in run.by_kind[kind]]


def counts_text(counts):
    return ", ".join(f"{name} {count}건" for name, count in counts.items())


def gap_between(run, kinds, first, last):
    return any(first < gap["first"] < last and kinds.intersection(gap["n"]) for gap in run.gap_rows)


def epoch_boundaries(run):
    return sorted(run.trace_boundaries)


def unfolded_streams(run):
    """Find per-frame damage that stayed in damage rows instead of a damage.dot summary."""
    streams, live = [], defaultdict(list)
    boundaries = epoch_boundaries(run)
    for event in run.by_kind["damage"]:
        reported = event.data["reported"]
        if (health_ratio(event.data) is None or not check_store.finite_number(reported) or reported >= 0
                or event.data.get("ignored") or event.data.get("attackerUnverified")):
            continue
        # A run transition clears the recorder's streams.
        source = (bisect_right(boundaries, event.seq), key(event.data, "target"), key(event.data, "attacker"))
        live[source] = [rows for rows in live[source] if event.ms - rows[-1].ms <= DOT_STREAM_GAP_MS]
        for rows in live[source]:
            if 1 / DOT_STREAM_SIZE_RATIO <= reported / rows[-1].data["reported"] <= DOT_STREAM_SIZE_RATIO:
                rows.append(event)
                break
        else:
            streams.append([event])
            live[source].append(streams[-1])
    return [rows[0].ref(rows=len(rows), durationMs=round(rows[-1].ms - rows[0].ms, 3),
                        reason="프레임마다 이어진 피해가 묶이지 않음")
            for rows in streams if rows[-1].ms - rows[0].ms >= DOT_STREAM_LIMIT_MS]


def dot_windows(runs):
    unfolded = [evidence for run in runs for evidence in unfolded_streams(run)]
    if unfolded:
        rows = sum(evidence["rows"] for evidence in unfolded)
        return observation(COMBAT, "damage.dot", events_of(runs, "damage"),
                           f"damage로 남은 연속 피해 {len(unfolded)}개 흐름 {rows}줄", status=ANOMALY, evidence=unfolded)
    events = events_of(runs, "damage.dot")
    comparisons = 0
    uncertain = []
    for run in runs:
        previous = {}
        boundaries = epoch_boundaries(run)
        for event in run.by_kind["damage.dot"]:
            pair = (key(event.data, "target"), key(event.data, "attacker"))
            if None in pair:
                # Distinct unverified or unloaded sources can serialize to the same null.
                uncertain.append(event.ref(reason="대상 또는 공격자 식별 불가"))
                continue
            last = previous.get(pair)
            previous[pair] = event
            if last is None or bisect_right(boundaries, last.seq) != bisect_right(boundaries, event.seq):
                continue
            if last.data.get("partial") or event.data.get("partial"):
                continue  # A save or a load cut the window short.
            comparisons += 1
            distance = event.ms - last.ms
            if distance < DOT_WINDOW_MS:
                uncertain.append(event.ref(previousSeq=last.seq, intervalMs=round(distance, 3),
                                           reason="폴링 지연으로 창 간격보다 제출 간격이 짧을 수 있음"))
    reason = f"같은 실행·대상·공격자의 연속 요약 {comparisons}쌍 대조"
    note = "ms는 폴링 제출 시각이며 첫 틱 시각은 기록되지 않음"
    if not comparisons:
        return observation(COMBAT, "damage.dot", events, f"{reason} · {note}", status=UNSEEN)
    if uncertain:
        return observation(COMBAT, "damage.dot", events, f"{reason} · 해석 불가 {len(uncertain)}건 · {note}",
                           status=UNAVAILABLE, evidence=uncertain)
    return observation(COMBAT, "damage.dot", events, f"{reason} · {note}")


def parry_windows(runs):
    events = events_of(runs, "parry")
    duplicates, unknown = [], []
    for run in runs:
        previous = {}
        for event in run.by_kind["parry"]:
            target = key(event.data, "target")
            if target is None:
                unknown.append(event.ref())
                continue
            last = previous.get(target)
            if last is not None and event.ms - last.ms <= PARRY_WINDOW_MS:
                duplicates.append(event.ref(previousSeq=last.seq, intervalMs=round(event.ms - last.ms, 3)))
            previous[target] = event
    if duplicates:
        return observation(COMBAT, "parry", events, f"동일 대상의 {PARRY_WINDOW_MS}ms 이내 중복 {len(duplicates)}건",
                           status=ANOMALY, evidence=duplicates)
    if unknown:
        return observation(COMBAT, "parry", events, f"대상 식별 불가 {len(unknown)}건", status=UNAVAILABLE,
                           evidence=unknown)
    return observation(COMBAT, "parry", events, f"대상별 {PARRY_WINDOW_MS}ms 이내 중복 0건")


def crisis_recovery(runs):
    repeats = []
    for run in runs:
        boundaries = epoch_boundaries(run)
        previous = {}
        for event in run.by_kind["crisis"]:
            band = event.data["band"]
            epoch = bisect_right(boundaries, event.seq)
            last = previous.get((epoch, band))
            if last is not None:
                repeats.append(event.ref(band=band, previousSeq=last.seq))
            previous[epoch, band] = event
    counts = Counter(entry["band"] for entry in repeats)
    reason = counts_text({f"{band}% 재발동": counts[band] for band in CRISIS_BANDS})
    if repeats:
        reason += " · 기록에서 회복 폴의 표본 수락을 확인할 수 없음"
    return Finding(COMBAT, "crisis.rearm", UNAVAILABLE if repeats else UNSEEN, len(repeats), reason, repeats)


def kill_moves(runs):
    matches, uncertain = [], []
    intervals = 0
    for run in runs:
        state = [event for event in run.by_kind["player.state"] if event.data["what"] == "killMove"]
        kills = [event for event in run.by_kind["kill"] if key(event.data, "killer") == "player"]
        kill_seqs = [event.seq for event in kills]
        intervals += sum(event.data["value"] for event in state)
        for start, stop in zip(state, state[1:] + [None]):
            if not start.data["value"]:
                continue
            if stop is None or stop.data["value"]:
                uncertain.append(start.ref(reason="killMove=false 닫힘 미관측"))
            elif gap_between(run, {"player.state"}, start.seq, stop.seq):
                uncertain.append(start.ref(closeSeq=stop.seq, reason="구간 안에 player.state gap"))
            else:
                first = bisect_right(kill_seqs, start.seq)
                last = bisect_right(kill_seqs, stop.seq)
                matches.extend(kill.ref(stateSeq=start.seq, closeSeq=stop.seq)
                               for kill in kills[first:last])
    status = UNAVAILABLE if uncertain else PASS if matches else UNSEEN
    return Finding(COMBAT, "kill.killMove", status, len(matches),
                   f"플레이어 처형 상태 {intervals}회 · 닫힌 구간 내 플레이어 처치 {len(matches)}건 "
                   f"· 확인할 수 없는 구간 {len(uncertain)}개", uncertain + matches)


def bow_sequences(runs):
    shots = events_of(runs, "bowShot")
    pairs, partial_pairs, after_cancel, uncertain = [], [], [], []
    for run in runs:
        boundaries = epoch_boundaries(run)
        fired = run.by_kind["bowShot"]
        tags = {"bowdrawstart": "start", "bowdrawn": "full", "bowrelease": "release", "arrowrelease": "release"}
        signals = [(event.ms, event.seq, "shot", event) for event in fired]
        for event in run.by_kind["anim"]:
            signal = tags.get(event.data["tag"].lower())
            if event.data["id"] == "player" and signal is not None:
                signals.append((event.ms - event.data["lagMs"], event.seq, signal, event))
        for event in run.by_kind["action"]:
            action = event.data["type"]
            if key(event.data, "actor") == "player" and action in (5, 6):
                signals.append((event.ms, event.seq, "full" if action == 5 else "release", event))
        full, canceled = None, None
        cancel_starts = {}
        for captured_ms, seq, signal, event in sorted(signals):
            if signal == "full":
                full, canceled = (captured_ms, seq, event), None
            elif signal == "start":
                # A new draw with no release since the full draw means it was given up. The tag can come twice per draw.
                if full is not None:
                    full, canceled = None, (full, event)
            elif signal == "release":
                full = None
            elif signal == "shot":
                if canceled is not None:
                    (drawn_ms, drawn_seq, drawn), restarted = canceled
                    seqs = (drawn.seq, restarted.seq, event.seq)
                    first, last = min(seqs), max(seqs)
                    if (bisect_right(boundaries, first) == bisect_right(boundaries, last)
                            and not gap_between(run, {"anim", "action", "bowShot"}, first, last)):
                        entry = event.ref(previousSeq=drawn.seq, drawSeq=restarted.seq)
                        if event.data["fullDraw"]:
                            uncertain.append({**entry, "reason": "취소 신호 뒤 첫 발이 fullDraw=true"})
                        else:
                            after_cancel.append(entry)
                            cancel_starts[event.seq] = ((drawn_ms, drawn_seq), entry)
                full, canceled = None, None
        for first, second, third in zip(fired, fired[1:], fired[2:] + [None]):
            if not first.data["fullDraw"] or second.data["fullDraw"]:
                continue
            epoch = bisect_right(boundaries, first.seq)
            if bisect_right(boundaries, second.seq) != epoch:
                continue
            pair = second.ref(previousSeq=first.seq)
            if gap_between(run, {"bowShot"}, first.seq, second.seq):
                partial_pairs.append({**pair, "reason": "두 발 사이에 bowShot gap"})
                continue
            if third is None or third.seq not in cancel_starts or bisect_right(boundaries, third.seq) != epoch:
                continue
            draw, cancel = cancel_starts[third.seq]
            if draw > (second.ms, second.seq) and not gap_between(run, {"bowShot"}, second.seq, third.seq):
                pairs.append({**pair, "afterCancelSeq": third.seq, "drawSeq": cancel["drawSeq"]})
    status = PASS if pairs else UNAVAILABLE if partial_pairs else UNSEEN
    yield Finding(COMBAT, "bowShot.sequence", status, len(pairs),
                  f"완전 당김 → 짧은 당김 → 취소 추정 뒤 짧은 당김 {len(pairs)}회", pairs + partial_pairs)
    status = UNAVAILABLE if uncertain or shots and not after_cancel else PASS if after_cancel else UNSEEN
    yield Finding(COMBAT, "bowShot.afterCancel", status, len(uncertain) + len(after_cancel),
                  f"완전 당김 뒤 놓지 않고 새로 당긴 첫 발 fullDraw=false {len(after_cancel)}건"
                  " · 태그와 액션으로 취소를 추정", uncertain + after_cancel)


def sneaking_when(run, samples, event):
    """Return the row that holds at the event, or None if a late or lost change leaves the state open."""
    index = bisect_right(samples, event.ms, key=lambda sample: sample.ms)
    if not index:
        return None
    current = samples[index - 1]
    change = next((sample for sample in samples[index:] if sample.data["value"] != current.data["value"]), None)
    if change is not None and change.ms - event.ms < SNEAK_POLL_MS:
        return None
    # The recorder writes a lost change again at a later poll.
    if gap_between(run, {"player.state"}, current.seq, change.seq if change is not None else math.inf):
        return None
    return current


def sneaking_detection(runs):
    """Find enemies that start a fight with the sneaking player, unless the player struck first, and then attack."""
    matches, uncertain = [], []
    gave_up = 0
    for run in runs:
        samples = sorted((event for event in run.by_kind["player.state"] if event.data["what"] == "sneaking"),
                         key=lambda sample: sample.ms)
        strikes, attacks = defaultdict(list), defaultdict(list)
        for kind, attacker_field in (("hit", "cause"), ("damage", "attacker")):
            for event in run.by_kind[kind]:
                attacker, target = key(event.data, attacker_field), key(event.data, "target")
                if attacker == "player":
                    strikes[target].append(event)
                elif target == "player":
                    attacks[attacker].append(event)
        previous, ended = {}, {}
        for event in run.by_kind["combat"]:
            actor = key(event.data, "actor")
            if actor in (None, "player"):
                continue
            prior = previous.get(actor)
            previous[actor] = event
            if event.data["state"] != 1 or key(event.data, "target") != "player":
                continue
            searched = prior is not None and prior.data["state"] == 2 and key(prior.data, "target") == "player"
            if searched and event.ms - prior.ms < SEARCH_END_MS:
                gave_up += 1
                ended[actor] = previous.pop(actor)
                continue
            if prior is not None and not searched:
                continue
            state = sneaking_when(run, samples, event)
            if state is not None and not state.data["value"]:
                continue
            entry = event.ref() if state is None else event.ref(stateSeq=state.seq)
            if searched:
                uncertain.append({**entry, "previousSeq": prior.seq, "reason": "수색→전투가 들킴인지 게임에서 확인하지 못함"})
                continue
            end = ended.get(actor)
            if any((end is None or strike.ms > end.ms) and strike.ms <= event.ms + STRIKE_JOIN_MS
                   for strike in strikes[actor]):
                continue
            attack = next((attack for attack in attacks[actor] if 0 <= attack.ms - event.ms <= FOUND_ATTACK_MS), None)
            if attack is None:
                uncertain.append({**entry, "reason": "전투 시작 뒤 그 적의 공격 미관측"})
                continue
            entry["attackSeq"] = attack.seq
            if state is None:
                uncertain.append({**entry, "reason": "그 순간의 은신 상태를 정할 수 없음"})
            elif gap_between(run, {"combat", "hit", "damage"}, 0 if end is None else end.seq, attack.seq):
                uncertain.append({**entry, "reason": "앞선 전투 또는 타격 기록 유실"})
            else:
                matches.append(entry)
    status = PASS if matches else UNAVAILABLE if uncertain else UNSEEN
    return Finding(LIFE, "sneaking.detected", status, len(matches),
                   f"은신한 플레이어에게 먼저 전투를 시작해 공격한 적 {len(matches)}건"
                   f" · 수색을 포기하고 전투가 풀린 {gave_up}건은 들킴으로 세지 않음",
                   matches + uncertain)


def plugin_for(form):
    plugin, _, _ = form["key"].rpartition(":")
    return unquote(plugin).translate(ASCII_LOWER)


def effect_windows(runs, coverage):
    effects = events_of(runs, "effect")
    anomalies, uncertain = [], []
    for run in runs:
        boundaries = epoch_boundaries(run)
        recent, losses = deque(), deque()
        live_keys = Counter()
        previous = {}
        epoch = 0
        row_seqs = [row["seq"] for row in run.events]
        gaps = iter(gap for gap in run.gap_rows if "effect" in gap["n"])
        gap = next(gaps, None)
        possible_losses = 0
        for event in run.by_kind["effect"]:
            current_epoch = bisect_right(boundaries, event.seq)
            if current_epoch != epoch:
                recent.clear()
                losses.clear()
                live_keys.clear()
                previous.clear()
                possible_losses = 0
                epoch = current_epoch
            cutoff = event.ms - EFFECT_WINDOW_MS
            while recent and recent[0][0] < cutoff:
                _, expired = recent.popleft()
                live_keys[expired] -= 1
                if not live_keys[expired]:
                    del live_keys[expired]
                    previous.pop(expired, None)
            while gap and gap["first"] < event.seq:
                index = bisect_right(row_seqs, gap["last"])
                latest = run.events[index]["ms"]
                if latest > cutoff and bisect_right(boundaries, gap["first"]) == epoch:
                    count = gap["n"]["effect"]
                    losses.append((latest, count))
                    possible_losses += count
                gap = next(gaps, None)
            while losses and losses[0][0] <= cutoff:
                possible_losses -= losses.popleft()[1]
            combination = tuple(key(event.data, name) for name in ("target", "caster", "effect"))
            prior = previous.get(combination)
            possible_windows = len(live_keys) + possible_losses
            if prior is not None:
                last, windows = prior
                interval = event.ms - last.ms
                entry = event.ref(previousSeq=last.seq, intervalMs=round(interval, 3))
                if windows >= EFFECT_WINDOW_LIMIT:
                    uncertain.append({**entry, "reason": f"첫 기록 직전 활성 창이 {windows}개까지 가능해 "
                                                          f"{EFFECT_WINDOW_LIMIT:,}개 상한 예외를 가를 수 없음"})
                elif interval <= EFFECT_REPEAT_ANOMALY_MS:
                    anomalies.append({**entry, "reason": "같은 대상·시전자·효과가 1,900ms 이내에 다시 기록됨"})
                else:
                    uncertain.append({**entry, "reason": "적용과 제출 시각 차이로 2초 억제 위반을 가를 수 없음"})
            previous[combination] = (event, possible_windows)
            recent.append((event.ms, combination))
            live_keys[combination] += 1
    status = ANOMALY if anomalies else UNAVAILABLE if uncertain else PASS if all(coverage.values()) else UNSEEN
    return observation(EFFECTS, "effect", effects, counts_text(coverage), status=status,
                       evidence=anomalies + uncertain or None)


def adapter_rows(health, group):
    adapters = health.get("adapters")
    table = adapters.get(group) if isinstance(adapters, dict) else None
    return table if isinstance(table, dict) else {}


def adapter_row_error(group, row):
    if not isinstance(row, dict):
        return "어댑터 행은 객체여야 함"
    tag = group == "AnimTags"
    if row.get("kind") != ("tag" if tag else "plugin"):
        return "kind가 어댑터 그룹과 다름"
    if "loaded" not in row or (row["loaded"] is not None if tag else not boolean(row["loaded"])):
        return "loaded는 플러그인에서 불리언, 태그에서 null이어야 함"
    if not check_store.number(row.get("hits")):
        return "hits는 부호 없는 64비트 정수여야 함"
    if row["loaded"] is False and row["hits"]:
        return "로드되지 않은 플러그인에 hits가 있음"
    return None


def ignored_effects(runs, health, unavailable):
    item = "effect.ignore"
    if unavailable:
        return Finding(EFFECTS, item, UNAVAILABLE, 0, unavailable, [])
    if not any(run.events for run in runs):
        return Finding(EFFECTS, item, UNAVAILABLE, 0, "health.json과 대조할 실행 사건 없음", [])
    adapters = adapter_rows(health, "EffectIgnorePlugins")
    if not adapters or any(adapter_row_error("EffectIgnorePlugins", row) for row in adapters.values()):
        return Finding(EFFECTS, item, UNAVAILABLE, 0, "유효한 health.json EffectIgnorePlugins 행이 필요함", [])
    loaded = {name.translate(ASCII_LOWER): row["hits"] for name, row in adapters.items() if row["loaded"]}
    leaks = [event for event in events_of(runs, "effect") if plugin_for(event.data["effect"]) in loaded]
    hits = sum(loaded.values())
    controls = sum(count > 0 for count in loaded.values())
    reason = f"무시 플러그인 hits 양수 {controls}/{len(loaded)}개 · hits {hits} · 효과 줄 {len(leaks)}건"
    dropped = sum(run.gaps["effect"] for run in runs)
    if leaks:
        status = ANOMALY
    elif dropped:
        status = UNAVAILABLE
    elif loaded and controls == len(loaded):
        status = PASS
    else:
        status = UNSEEN
    if dropped:
        reason += f" · 출처를 확인할 수 없는 effect gap {dropped}건"
    return Finding(EFFECTS, item, status, hits, reason, [event.ref() for event in leaks])


def animation_joins(runs):
    players, enemies, mappings = [], [], []
    orphans, duplicates = [], []
    for run in runs:
        by_id = {}
        for mapping in run.by_kind["anim.actor"]:
            prior = by_id.setdefault(mapping.data["id"], mapping)
            if prior is not mapping:
                duplicates.append(mapping.ref(previousSeq=prior.seq))
            mappings.append(mapping)
        for event in run.by_kind["anim"]:
            if event.data["id"] == "player":
                players.append(event)
                continue
            enemies.append(event)
            if event.data["id"] not in by_id:
                orphans.append(event.ref())
    yield observation(ANIM, "anim", players + enemies, "기록 태그의 ID·길이·제출 지연 확인")
    yield observation(ANIM, "anim.player", players, "플레이어 태그")
    yield observation(ANIM, "anim.enemy", enemies, f"같은 실행·ID로 매핑 없는 태그 {len(orphans)}건",
                      status=ANOMALY if orphans else None, evidence=orphans or None)
    yield observation(ANIM, "anim.actor", mappings, f"실행·ID 중복 매핑 {len(duplicates)}건",
                      status=ANOMALY if duplicates else None, evidence=duplicates or None)


def read_health(path):
    health = check_store.json_value(path.read_text(encoding="utf-8-sig"))
    if not isinstance(health, dict):
        raise ValueError("JSON 객체가 필요함")
    return health


@dataclass(frozen=True)
class ProcessStart:
    at: datetime
    plugin: str
    runtime: str
    enabled: bool


def read_log(path):
    starts, limits = [], []
    timestamped = False
    with path.open(encoding="utf-8-sig", errors="replace") as source:
        for number, line in enumerate(source, 1):
            date, _, message = line.strip().partition(" ")
            try:
                at = timestamp(date)
            except ValueError:
                continue
            timestamped = True
            start = START_MESSAGE.fullmatch(message)
            if start:
                starts.append(ProcessStart(at, start[1], start[2], start[3] == "true"))
            if message.startswith("Animation enemy graph limit reached"):
                match = LIMIT_MESSAGE.fullmatch(message)
                maximum, occurrences = map(int, match.groups()) if match else (None, None)
                limits.append((at, number, maximum, occurrences))
    if not timestamped:
        raise ValueError("시각이 붙은 로그 줄이 없음")
    return sorted(starts, key=lambda start: start.at), limits


def log_process(run, log):
    if log is None:
        return None, None
    starts, _ = log
    prior = [start for start in starts if start.at <= run.started]
    following = next((start.at for start in starts if start.at > run.started), None)
    if prior:
        start = prior[-1]
        if start.enabled and (start.plugin, start.runtime) == (run.header["plugin"], run.header["runtime"]):
            return start, following
    return None, following


def sole_process_run(run, starts, process, process_end):
    # The text log delimits the process. The run catalog supplies its run starts.
    same_process = [(at, run_id) for at, run_id in starts
                    if process.at <= at and (process_end is None or at < process_end)]
    return run.cataloged and same_process == [(run.started, run.id)]


def file_time(path):
    return datetime.fromtimestamp(path.stat().st_mtime, timezone.utc)


def health_scope(runs, starts, health_path, log):
    if len(runs) != 1:
        return "health.json 귀속은 실행 하나를 선택해야 확인할 수 있음"
    run = runs[0]
    process, process_end = log_process(run, log)
    if process is None:
        return "health.json과 같은 프로세스인지 확인할 기록기 시작 로그 없음"
    same_process = [(at, run_id) for at, run_id in starts
                    if process.at <= at and (process_end is None or at < process_end)]
    if (not same_process or same_process[-1] != (run.started, run.id)
            or sum(at == run.started for at, _ in same_process) != 1
            or (not run.cataloged and run.structure.ended)):
        return "선택한 실행이 health.json을 쓴 프로세스의 마지막 실행인지 확인할 수 없음"
    try:
        health_time, run_time = file_time(health_path), file_time(run.path)
    except (OSError, ValueError, OverflowError):
        return "health.json과 실행 파일의 수정 시각을 확인할 수 없음"
    if not run.events:
        return "health.json과 대조할 실행 사건 시각 없음"
    first_ms, last_ms = min(row["ms"] for row in run.events), max(row["ms"] for row in run.events)
    if (min(health_time, run_time) < run.started
            or (process_end is not None and max(health_time, run_time) >= process_end)
            or abs(health_time - run_time) > HEALTH_WRITE_INTERVAL
            or (run.started - process.at - UTC_PRECISION).total_seconds() * 1000 > first_ms
            or (health_time - process.at - HEALTH_WRITE_INTERVAL).total_seconds() * 1000 > last_ms
            or (run_time + UTC_PRECISION - run.started).total_seconds() * 1000 < last_ms - first_ms):
        return "health.json과 실행 파일의 수정 시각이 실행·프로세스 범위 또는 62초 기록 주기와 맞지 않음"
    return None


@dataclass
class Trace:
    started: datetime
    runtime: str
    status_ms: float | None
    dropped: int
    pending: int
    switches: list
    load_signals: list


def read_race_trace(path):
    with path.open(encoding="utf-8-sig") as source:
        header = check_store.json_value(next(source, ""))
        if (not isinstance(header, dict) or header.get("type") != "header" or header.get("schema") != 1
                or header.get("mode") != "recorder" or not nonempty_text(header.get("runtime"))
                or not nonempty_text(header.get("startedUtc")) or not check_store.number(header.get("qpcHz"), 1)
                or not check_store.number(header.get("startedQpc"))):
            raise ValueError("기록기 측정판 trace의 시각 헤더가 필요함")
        started = timestamp(header["startedUtc"])
        origin, hz = header["startedQpc"], header["qpcHz"]
        status_qpc = None
        dropped = 0
        pending = 0
        switches = []
        load_signals = []
        for number, line in enumerate(source, 2):
            if not line.endswith("\n"):
                break  # A running trace can have a partial last line.
            row = check_store.json_value(line)
            if not isinstance(row, dict) or not check_store.number(row.get("qpc"), origin):
                raise ValueError(f"trace 줄 {number}의 QPC 형식 오류")
            ms = (row["qpc"] - origin) * 1000 / hz
            if row.get("type") == "status":
                if not check_store.number(row.get("dropped")) or not check_store.number(row.get("pending")):
                    raise ValueError(f"trace 줄 {number}의 dropped 또는 pending 형식 오류")
                if status_qpc is None or row["qpc"] >= status_qpc:
                    status_qpc, pending = row["qpc"], row["pending"]
                dropped = max(dropped, row["dropped"])
            if row.get("type") == "call" and row.get("metric") == "race.switch":
                if not check_store.number(row.get("seq"), 1):
                    raise ValueError(f"trace 줄 {number}의 seq 형식 오류")
                switches.append((ms, row["seq"]))
            if row.get("type") == "call" and row.get("metric") in ("load", "revert"):
                load_signals.append(ms)
    status_ms = (status_qpc - origin) * 1000 / hz if status_qpc is not None else None
    return Trace(started, header["runtime"], status_ms, dropped, pending, sorted(switches), sorted(load_signals))


def auxiliary(path, flag, description, reader):
    if path is None:
        return None, f"{flag} {description} 입력 없음"
    try:
        return reader(path), None
    except FileNotFoundError:
        return None, f"{flag} {description} 파일 없음"
    except (OSError, ValueError, RecursionError, OverflowError):
        return None, f"{flag} {description}을 형식에 맞게 읽을 수 없음"


def run_intervals(runs, starts):
    counts = Counter(at for at, _ in starts)
    dates = sorted(counts)
    for run in runs:
        following = bisect_left(dates, run.started)
        if counts[run.started] == 1:
            following += 1
        yield run, dates[following] if following < len(dates) else None


def animation_limit(runs, starts, log, unavailable):
    item = "anim.limit"
    if unavailable or not any(run.events for run in runs):
        return Finding(ANIM, item, UNAVAILABLE, 0, unavailable or "로그를 연결할 실행 사건 시각 없음", [])
    _, limits = log
    boundaries = sorted({at for at, _ in starts})
    matches, uncertain = [], []
    unmatched = 0
    unknown_bounds = []
    for run, next_start in run_intervals(runs, starts):
        if not run.events:
            continue
        process, process_end = log_process(run, log)
        if process is None:
            unmatched += 1
            continue
        if not run.cataloged:
            unknown_bounds.append({"run": run.id, "reason": "평면 파일과 프로세스 로그로 이웃 실행 경계를 확인할 수 없음"})
            continue
        max_ms = max(row["ms"] for row in run.events) + LOG_REPORT_DELAY_MS
        for at, line, maximum, occurrences in limits:
            offset_ms = (at - process.at).total_seconds() * 1000
            if (at < max(process.at, run.started - LOG_BOUNDARY) or offset_ms > max_ms
                    or (next_start is not None and at > next_start + LOG_BOUNDARY)
                    or (process_end is not None and at >= process_end)):
                continue
            index = bisect_right(boundaries, at + LOG_BOUNDARY)
            if index and boundaries[index - 1] >= at - LOG_BOUNDARY:
                entry = {"logLine": line, "reason": "실행 시작 경계 앞뒤 250ms 이내"}
                if entry not in uncertain:
                    uncertain.append(entry)
            elif run.started <= at and (next_start is None or at < next_start):
                matches.append({"run": run.id, "logLine": line, "max": maximum, "occurrences": occurrences})
    bad = [entry for entry in matches if entry["max"] != ENEMY_LIMIT or not entry["occurrences"]]
    cumulative = len(events_of(runs, "anim.actor"))
    status = ANOMALY if bad else UNAVAILABLE if uncertain or unmatched or unknown_bounds else PASS if matches else UNSEEN
    reason = f"실행 범위의 상한 로그 {len(matches)}줄 · 설정 상한 {ENEMY_LIMIT} · 누적 매핑 {cumulative}건"
    if bad:
        reason += f" · 상한 또는 occurrences 오류 {len(bad)}줄"
    if uncertain or unmatched:
        reason += f" · 실행 경계 근처 {len(uncertain)}줄 · 시작 로그로 확인할 수 없는 실행 {unmatched}건"
    if unknown_bounds:
        reason += f" · 이웃 실행 경계를 확인할 수 없는 실행 {len(unknown_bounds)}건"
    return Finding(ANIM, item, status, len(matches), reason, (bad or matches) + uncertain + unknown_bounds)


@dataclass(frozen=True)
class TraceClock:
    start_ms: float
    earliest_origin: float
    latest_origin: float
    earliest_end: float
    latest_end: float


def trace_clock(run, next_start, log, trace):
    process, process_end = log_process(run, log)
    start_ms = (run.started - trace.started).total_seconds() * 1000
    if (process is None or not run.events or run.header["runtime"] != trace.runtime
            or not timedelta(0) <= trace.started - process.at <= TRACE_START_LIMIT or start_ms < 0):
        return None, "실행과 trace의 공통 시작 로그·런타임·시각 범위 확인 불가"
    # Recorder ms starts before the startup log. The run header precedes
    # its first event. They bound the recorder's UTC origin on both sides.
    first_ms = min(row["ms"] for row in run.events)
    last_ms = max(row["ms"] for row in run.events)
    earliest_origin = start_ms - first_ms
    latest_origin = (process.at + UTC_PRECISION - trace.started).total_seconds() * 1000
    earliest_end = earliest_origin + last_ms
    latest_end = latest_origin + last_ms
    following = min((at for at in (next_start, process_end) if at is not None), default=None)
    if following is not None:
        next_ms = (following - trace.started).total_seconds() * 1000
        if earliest_end >= next_ms + UTC_PRECISION_MS:
            return None, "실행의 마지막 사건 시각과 다음 실행 경계가 맞지 않음"
        earliest_end = min(earliest_end, next_ms)
        latest_end = min(latest_end, next_ms + UTC_PRECISION_MS)
    if earliest_origin > latest_origin or latest_end > trace.status_ms:
        return None, "두 시계의 시작 범위가 맞지 않거나 trace 상태가 실행 끝에 못 미침"
    return TraceClock(start_ms, earliest_origin, latest_origin, earliest_end, latest_end), None


def add_trace_boundaries(runs, trace, clocks):
    for run in runs:
        clock, _ = clocks.get(run.id, (None, None))
        if clock is None:
            continue
        ms_values = [row["ms"] for row in run.events]
        if ms_values != sorted(ms_values):
            continue
        for signal in trace.load_signals:
            if clock.start_ms <= signal <= clock.latest_end:
                first = bisect_left(ms_values, signal - clock.latest_origin)
                last = bisect_right(ms_values, signal - clock.earliest_origin)
                run.trace_boundaries.extend(row["seq"] for row in run.events[first:last + 1])


def animation_race_switch(runs, trace, unavailable, clocks):
    item = "anim.raceSwitch"
    if unavailable:
        return Finding(ANIM, item, UNAVAILABLE, 0, unavailable, [])
    if trace.dropped:
        return Finding(ANIM, item, UNAVAILABLE, 0, f"trace dropped={trace.dropped} · 마지막 전환을 확인할 수 없음", [])
    if trace.pending:
        return Finding(ANIM, item, UNAVAILABLE, 0, f"trace pending={trace.pending} · 마지막 전환을 확인할 수 없음", [])
    if trace.status_ms is None:
        return Finding(ANIM, item, UNAVAILABLE, 0, "trace의 dropped 상태 보고 없음", [])
    observed = 0
    evidence, ambiguous = [], []
    for run in runs:
        clock, reason = clocks[run.id]
        if clock is None:
            ambiguous.append({"run": run.id, "reason": reason})
            continue
        switches = [(ms, seq) for ms, seq in trace.switches if clock.start_ms <= ms <= clock.latest_end]
        if not switches:
            continue
        observed += 1
        switch_ms, switch_seq = switches[-1]
        if switch_ms < clock.start_ms + UTC_PRECISION_MS or switch_ms >= clock.earliest_end:
            ambiguous.append({"run": run.id, "traceSeq": switch_seq, "reason": "마지막 전환이 실행 경계의 시각 범위에 걸림"})
            continue
        captured = [(event, event.ms - event.data["lagMs"]) for event in run.by_kind["anim"]
                    if event.data["id"] == "player"]
        confirmed = [event for event, ms in captured if clock.earliest_origin + ms > switch_ms]
        if confirmed:
            evidence.extend(event.ref(traceSeq=switch_seq) for event in confirmed)
        else:
            entry = {"run": run.id, "traceSeq": switch_seq}
            if any(clock.latest_origin + ms > switch_ms for _, ms in captured):
                ambiguous.append({**entry, "reason": "태그 캡처 시각과 전환 시각의 선후가 시작 범위에 따라 달라짐"})
            else:
                evidence.append(entry)
    count = sum("seq" in entry for entry in evidence)
    status = UNAVAILABLE if count or ambiguous or not runs else UNSEEN
    reason = (f"마지막 race.switch가 있는 실행 {observed}건 · 이후 캡처된 플레이어 태그 {count}건"
              " · trace QPC를 UTC로 환산, 기록기 ms 시작은 첫 사건·실행 헤더와 시작 로그 사이로 한정")
    if ambiguous:
        reason += f" · 판단할 수 없는 실행 {len(ambiguous)}건"
    if observed:
        reason += " · race.switch 호출 대상의 플레이어 여부를 확인할 수 없음"
    return Finding(ANIM, item, status, count, reason, ambiguous + evidence)


def item_moved(event):
    data = event.data
    return data["count"] != 0 and ("item" in data or "itemId" in data)


def barter(runs):
    merchants = events_of(runs, "barter.merchant")
    joined, anomalies, unavailable, unseen = [], [], [], []
    for run in runs:
        menus = [event for event in run.by_kind["menu"] if event.data["name"] == "BarterMenu"]
        ordered = [(event.seq, kind, event) for kind, events in
                   (("menu", menus), ("merchant", run.by_kind["barter.merchant"]), ("item", run.by_kind["item"]))
                   for event in events]
        opening, merchant, moves = None, None, []
        for _, kind, event in sorted(ordered):
            if kind == "menu":
                if event.data["opening"]:
                    if opening is not None:
                        unavailable.append(opening.ref(reason="다음 거래창 전 닫힘 미관측"))
                    opening, merchant, moves = event, None, []
                elif opening is not None:
                    window = opening.ref(openSeq=opening.seq, closeSeq=event.seq)
                    if merchant is None:
                        unavailable.append({**window, "reason": "거래창 안의 상인 개체 미관측"})
                    if not moves:
                        missing = unavailable if gap_between(run, {"item"}, opening.seq, event.seq) else unseen
                        missing.append({**window, "reason": "잡음을 제외한 물품·금화 이동 미관측"})
                    if gap_between(run, {"menu"}, opening.seq, event.seq):
                        unavailable.append({**window, "reason": "거래창 안에 menu gap"})
                    elif merchant is not None:
                        joined.extend(move.ref(merchantSeq=merchant.seq, openSeq=opening.seq, closeSeq=event.seq)
                                      for move in moves)
                    opening, merchant, moves = None, None, []
            elif kind == "merchant":
                if opening is None:
                    missing = unavailable if run.gaps["menu"] else anomalies
                    missing.append(event.ref(reason="앞선 BarterMenu 열림 없음"))
                elif merchant is not None:
                    missing = unavailable if gap_between(run, {"menu"}, merchant.seq, event.seq) else anomalies
                    missing.append(event.ref(previousSeq=merchant.seq, reason="한 거래창의 중복 상인"))
                else:
                    merchant = event
            elif (opening is not None and item_moved(event) and event.data.get("noise") is not True
                  and (key(event.data, "from") == "player") != (key(event.data, "to") == "player")):
                moves.append(event)
        if opening is not None:
            unavailable.append(opening.ref(reason="BarterMenu 닫힘 미관측"))
            if merchant is None:
                unavailable.append(opening.ref(reason="거래창 안의 상인 개체 미관측"))
            if not moves:
                unseen.append(opening.ref(reason="잡음을 제외한 물품·금화 이동 미관측"))
    reason = f"상인 {len(merchants)}건 · 같은 거래창의 잡음 외 물품·금화 이동 {len(joined)}건"
    status = ANOMALY if anomalies else UNAVAILABLE if unavailable else PASS if joined and not unseen else UNSEEN
    return observation(LIFE, "barter.merchant", merchants, reason, status=status,
                       evidence=anomalies + unavailable + unseen + joined)


def item_noise(runs, health, unavailable):
    table = adapter_rows(health, "ItemNoisePlugins")
    configured = {name.translate(ASCII_LOWER) for name, row in table.items()
                  if not adapter_row_error("ItemNoisePlugins", row) and row["loaded"]}
    marked = []
    missing = []
    for event in events_of(runs, "item"):
        data = event.data
        if data.get("noise") is True:
            marked.append(event)
        elif entity(data.get("item")) and plugin_for(data["item"]) in configured:
            missing.append(event.ref())
    reason = f"noise: true 이동 {len(marked)}건"
    if unavailable:
        return observation(LIFE, "item.noise", marked, f"{reason} · ItemNoisePlugins 대조 판정 불가 · {unavailable}",
                           status=UNAVAILABLE)
    if not table or any(adapter_row_error("ItemNoisePlugins", row) for row in table.values()):
        return observation(LIFE, "item.noise", marked, f"{reason} · 유효한 ItemNoisePlugins 진단 행 필요",
                           status=UNAVAILABLE)
    if missing:
        reason += f" · 로드된 ItemNoisePlugins 물품에 표시 누락 {len(missing)}건"
        return observation(LIFE, "item.noise", marked, reason, status=ANOMALY, evidence=missing)
    return observation(LIFE, "item.noise", marked, reason)


def stat_joins(runs, kind, name):
    signals = events_of(runs, kind)
    matched, missing = [], []
    for run in runs:
        values = sorted(run.by_kind["stat.baseline"] +
                        [event for event in run.by_kind["stat"] if event.data["stat"] == name],
                        key=lambda event: event.seq)
        increases = []
        previous = None
        for stat in values:
            if "stats" in stat.data:
                value = stat.data["stats"].get(name)
            else:
                value = stat.data["value"]
                if (previous is not None and value > previous[1]
                        and not gap_between(run, {"stat", "stat.baseline"}, previous[0].seq, stat.seq)):
                    increases.append((stat, previous[0]))
            previous = (stat, value) if value is not None else None
        available = deque(increases)
        transfers = deque()
        if kind == "pickpocket":
            # GameData.cpp adds ref=...;base=... only to non-player actors with an actor base.
            actor_fields = {"action": ("actor",), "anim.actor": ("actor",), "barter.merchant": ("merchant",),
                            "combat": ("actor", "target"), "consume": ("actor",), "kill": ("killer", "victim")}
            actors = {key(event.data, name) for event_type, fields in actor_fields.items()
                      for event in run.by_kind[event_type] for name in fields if entity(event.data.get(name))}
            actors.discard("player")
            for event in run.by_kind["item"]:
                source = key(event.data, "from")
                if (item_moved(event) and key(event.data, "to") == "player" and source
                        and (source in actors or ACTOR_REF_KEY.fullmatch(source))):
                    transfers.append(event)
        for event in run.by_kind[kind]:
            while available and available[0][0].ms < event.ms - STAT_JOIN_MS:
                available.popleft()
            while transfers and transfers[0].ms < event.ms - STAT_JOIN_MS:
                transfers.popleft()
            has_stat = available and available[0][0].ms <= event.ms + STAT_JOIN_MS
            has_transfer = transfers and transfers[0].ms <= event.ms + STAT_JOIN_MS
            reasons = []
            if not has_stat:
                reasons.append(f"직전 값보다 증가한 {name} 근거 없음")
            if kind == "pickpocket" and not has_transfer:
                reasons.append("NPC에서 플레이어로 이동한 물품 근거 없음")
            if reasons:
                missing.append(event.ref(reason=" · ".join(reasons)))
                continue
            stat, prior = available.popleft()
            entry = event.ref(statSeq=stat.seq, previousSeq=prior.seq, intervalMs=round(stat.ms - event.ms, 3))
            if kind == "pickpocket":
                transfer = transfers.popleft()
                entry["itemSeq"] = transfer.seq
                if ACTOR_REF_KEY.fullmatch(key(transfer.data, "from")):
                    entry["reason"] = "item.from의 ref=…;base=…는 액터 베이스가 있는 비플레이어 액터의 키"
            matched.append(entry)
    reason = f"{name} · ±{STAT_JOIN_MS}ms에서 증가한 통계 조인 {len(matched)}/{len(signals)}건"
    return observation(LIFE, kind, signals, reason, status=UNAVAILABLE if missing else None, evidence=missing + matched)


def chest_items(runs):
    signals = events_of(runs, "chest")
    matched, missing = [], []
    for run in runs:
        # The game raises Chests Looted without a TESTrackedStatsEvent, so the item taken with it is the evidence.
        transfers = deque(event for event in run.by_kind["item"]
                          if item_moved(event) and key(event.data, "to") == "player"
                          and key(event.data, "from") not in (None, "player"))
        for event in run.by_kind["chest"]:
            while transfers and transfers[0].ms < event.ms - STAT_JOIN_MS:
                transfers.popleft()
            if transfers and transfers[0].ms <= event.ms + STAT_JOIN_MS:
                transfer = transfers.popleft()
                matched.append(event.ref(itemSeq=transfer.seq, intervalMs=round(transfer.ms - event.ms, 3)))
                # The other items taken from the same container cannot support another chest row.
                transfers = deque(other for other in transfers if other.ms > event.ms + STAT_JOIN_MS
                                  or key(other.data, "from") != key(transfer.data, "from"))
            else:
                missing.append(event.ref(reason="플레이어가 꺼낸 물품 근거 없음"))
    reason = f"±{STAT_JOIN_MS}ms에서 플레이어가 꺼낸 물품 조인 {len(matched)}/{len(signals)}건"
    return observation(LIFE, "chest.item", signals, reason, status=UNAVAILABLE if missing else None,
                       evidence=missing + matched)


def furniture_pairs(runs):
    events = events_of(runs, "furniture")
    matched, anomalies, unpaired, uncertain = [], [], [], []
    for run in runs:
        pending = None
        # A run can begin or end while the player is using a piece of furniture.
        for event in run.by_kind["furniture"]:
            target = key(event.data, "furniture")
            if event.data["entering"]:
                if pending is not None:
                    missed = uncertain if gap_between(run, {"furniture"}, pending.seq, event.seq) else anomalies
                    missed.append(event.ref(previousSeq=pending.seq, reason="열린 가구 진입 중 다시 진입"))
                pending = event
            else:
                if pending is not None and ("furnitureRaw" in pending.data or "furnitureRaw" in event.data):
                    uncertain.append(event.ref(enterSeq=pending.seq, reason="furnitureRaw가 있어 가구 키를 대조할 수 없음"))
                    pending = None
                elif pending is not None and target == key(pending.data, "furniture"):
                    if gap_between(run, {"furniture"}, pending.seq, event.seq):
                        uncertain.append(event.ref(enterSeq=pending.seq, reason="진입·이탈 사이에 furniture gap"))
                    else:
                        matched.append(event.ref(enterSeq=pending.seq))
                    pending = None
                elif pending is not None:
                    missed = uncertain if gap_between(run, {"furniture"}, pending.seq, event.seq) else anomalies
                    missed.append(event.ref(previousSeq=pending.seq, reason="진입과 다른 가구에서 이탈"))
                    if missed is uncertain:
                        pending = None
                else:
                    unpaired.append(event.ref(reason="진입 미관측"))
        if pending is not None:
            unpaired.append(pending.ref(reason="이탈 미관측"))
    status = ANOMALY if anomalies else UNAVAILABLE if uncertain else UNSEEN if unpaired else None
    reason = f"실행·가구별 진입과 이탈 {len(matched)}쌍 · 한쪽만 관측 {len(unpaired)}건"
    return observation(LIFE, "furniture", events, reason, status=status,
                       evidence=anomalies or uncertain or unpaired or matched)


def stat_baselines(runs):
    events = events_of(runs, "stat.baseline")
    anomalies, uncertain = [], []
    for run in runs:
        values = run.by_kind["stat.baseline"]
        if len(values) > 1:
            anomalies.extend(event.ref(previousSeq=values[0].seq, reason="실행 내 중복 통계 기준선")
                             for event in values[1:])
        first_baseline = next((row["seq"] for row in run.events if row["t"] == "baseline"), None)
        for event in values:
            if first_baseline is None or first_baseline >= event.seq:
                issues = uncertain if gap_between(run, {"baseline"}, 0, event.seq) else anomalies
                issues.append(event.ref(reason="앞선 같은 실행의 baseline 미관측"))
    covered = sum(bool(run.by_kind["stat.baseline"]) for run in runs)
    status = ANOMALY if anomalies else UNAVAILABLE if uncertain else PASS if runs and covered == len(runs) else UNSEEN
    return observation(LIFE, "stat.baseline", events, f"기준선 관측 실행 {covered}/{len(runs)}건 · 실행당 1줄",
                       status=status, evidence=anomalies + uncertain or None)


def health_findings(health, unavailable, run_diagnostics_error):
    adapters = health.get("adapters")
    if unavailable or "adapters" not in health:
        yield Finding(HEALTH, "adapters", UNAVAILABLE, 0, unavailable or "health.json에 adapters 없음", [])
    elif not isinstance(adapters, dict):
        yield Finding(HEALTH, "adapters", UNAVAILABLE if run_diagnostics_error else ANOMALY, 0,
                      run_diagnostics_error or "adapters는 객체여야 함", [])
    else:
        groups = []
        for group, table in adapters.items():
            if not isinstance(table, dict):
                groups.append(Finding(HEALTH, f"adapters.{group}", UNAVAILABLE if run_diagnostics_error else ANOMALY,
                                      0, run_diagnostics_error or "어댑터 그룹은 객체여야 함", []))
                continue
            for name, row in table.items():
                item = f"adapters.{group}/{name}"
                if run_diagnostics_error:
                    groups.append(Finding(HEALTH, item, UNAVAILABLE, 0, run_diagnostics_error, []))
                    continue
                error = adapter_row_error(group, row)
                if error:
                    groups.append(Finding(HEALTH, item, ANOMALY, 0, error, []))
                    continue
                hits = row["hits"]
                loaded = json.dumps(row["loaded"])
                groups.append(Finding(HEALTH, item, PASS if hits else UNSEEN, hits, f"loaded={loaded} · hits={hits}", []))
        issues = sum(row.status == ANOMALY for row in groups)
        observed = sum(row.status == PASS for row in groups)
        status = UNAVAILABLE if run_diagnostics_error else ANOMALY if issues else PASS if observed else UNSEEN
        reason = run_diagnostics_error or f"hits 양수 {observed}개 · 형식이나 값 이상 {issues}개"
        yield Finding(HEALTH, "adapters", status, len(groups),
                      f"진단 행 {len(groups)}개 · {reason}", [])
        yield from groups

    statuses = {"pending": UNSEEN, "recorded": PASS, "unsupportedRuntime": UNAVAILABLE, "failed": ANOMALY}
    baseline = health.get("statBaseline")
    if run_diagnostics_error or "statBaseline" not in health:
        yield Finding(HEALTH, "statBaseline", UNAVAILABLE, 0, run_diagnostics_error or "health.json에 statBaseline 없음", [])
    elif not isinstance(baseline, str) or baseline not in statuses:
        yield Finding(HEALTH, "statBaseline", ANOMALY, 1, "정의되지 않은 statBaseline 상태", [])
    else:
        reasons = {"pending": "기준선 제출 대기 중", "recorded": "기준선 큐 제출 수락",
                   "unsupportedRuntime": "통계 조회를 지원하지 않는 런타임", "failed": "기준선 제출 재시도 만료"}
        yield Finding(HEALTH, "statBaseline", statuses[baseline], 1, f"{baseline} · {reasons[baseline]}", [])

    missing = health.get("barterMerchantMissing")
    item = "barterMerchantMissing"
    if run_diagnostics_error or item not in health:
        yield Finding(HEALTH, item, UNAVAILABLE, 0, run_diagnostics_error or f"health.json에 {item} 없음", [])
    elif not check_store.number(missing):
        yield Finding(HEALTH, item, ANOMALY, 0, f"{item}은 부호 없는 64비트 정수여야 함", [])
    else:
        yield Finding(HEALTH, item, ANOMALY if missing else PASS, missing, f"상인을 확인하지 못한 거래창 {missing}건", [])


def with_schema_errors(finding, errors):
    if not errors:
        return finding
    evidence = finding.evidence if finding.status == ANOMALY else []
    return Finding(finding.area, finding.item, ANOMALY, finding.count + len(errors),
                   f"등급·필드·값 오류 {len(errors)}건 · {finding.reason}", errors + evidence)


def findings_for(runs, starts, args, unreadable):
    health_path = args.health
    if health_path is None and args.store is not None:
        health_path = args.store / "health.json"
    health, health_error = auxiliary(health_path, "--health", "health.json", read_health)
    log, log_error = auxiliary(args.log, "--log", "TulliusNovelist.log", read_log)
    trace, trace_error = auxiliary(args.trace, "--trace", "trace JSONL", read_race_trace)
    clocks = {}
    if trace is not None and trace.status_ms is not None and not trace.dropped and not trace.pending:
        clocks = {run.id: trace_clock(run, next_start, log, trace)
                  for run, next_start in run_intervals(runs, starts)}
        add_trace_boundaries(runs, trace, clocks)
    if health_error is None and unreadable:
        health_error = "읽을 수 없는 실행 입력이 있어 health.json의 귀속을 확인할 수 없음"
    elif health_error is None:
        health_error = health_scope(runs, starts, health_path, log)
    run_diagnostics_error = health_error
    if run_diagnostics_error is None:
        run, = runs
        process, process_end = log_process(run, log)
        if not sole_process_run(run, starts, process, process_end):
            run_diagnostics_error = "선택 실행이 해당 프로세스의 유일한 실행인지 확인할 수 없음"
    health = health or {}
    invalid = validate_events(runs)

    big_hits = [event for event in events_of(runs, "damage") if event.data.get("bigHit")]
    crises = events_of(runs, "crisis")
    bands = Counter(event.data["band"] for event in crises)
    shots = events_of(runs, "bowShot")
    draws = Counter(event.data["fullDraw"] for event in shots)
    effects = events_of(runs, "effect")
    classes = Counter(event.data["classification"] for event in effects)
    effect_coverage = {group: sum(classes[name] for name in names) for group, names in EFFECT_GROUPS.items()}

    specialized = [
        observation(COMBAT, "crisis", crises, counts_text({f"{band}%": bands[band] for band in CRISIS_BANDS}),
                    status=PASS if len(bands) == len(CRISIS_BANDS) else UNSEEN),
        observation(COMBAT, "bowShot", shots, counts_text({name: draws[value] for value, name in
                                                          ((True, "fullDraw=true"), (False, "fullDraw=false"))}),
                    status=PASS if len(draws) == 2 else UNSEEN),
        effect_windows(runs, effect_coverage),
        dot_windows(runs), parry_windows(runs), *animation_joins(runs),
        item_noise(runs, health, health_error), barter(runs), furniture_pairs(runs), stat_baselines(runs),
        *(stat_joins(runs, kind, name) for kind, name in STAT_NAMES.items()), chest_items(runs),
    ]
    by_item = {row.item: row for row in specialized}
    supplements = {
        "damage": (observation(COMBAT, "damage.bigHit", big_hits, "bigHit=true와 critical 등급 관측"),),
        "crisis": (crisis_recovery(runs),),
        "kill": (kill_moves(runs),),
        "bowShot": tuple(bow_sequences(runs)),
        "effect": (ignored_effects(runs, health, run_diagnostics_error),),
        "anim": (by_item["anim.player"], by_item["anim.enemy"]),
        "anim.actor": (animation_limit(runs, starts, log, log_error),
                       animation_race_switch(runs, trace, trace_error, clocks)),
        "chest": (by_item["chest.item"],),
        "pickpocket": (sneaking_detection(runs),),
    }
    for kind, schema in SCHEMAS.items():
        if kind in ("menu", "player.state", "combat") and not invalid[kind]:
            continue
        item = "item.noise" if kind == "item" else kind
        finding = by_item.get(item)
        if finding is None:
            events = events_of(runs, kind)
            finding = observation(schema.area, item, events, "등급과 필수 필드 확인" if events else "사건 미관측")
        yield with_schema_errors(finding, invalid[kind])
        for related in supplements.get(kind, ()):
            yield with_schema_errors(related, invalid[related.item])
    yield from health_findings(health, health_error, run_diagnostics_error)


def evidence_text(entry):
    parts = [entry["run"][:8]] if "run" in entry else []
    for field_name, label in (("seq", "seq"), ("previousSeq", "앞 seq"), ("band", "위기 단계"),
                              ("stateSeq", "상태 seq"), ("traceSeq", "trace seq"), ("logLine", "로그 줄"),
                              ("statSeq", "통계 seq"), ("merchantSeq", "상인 seq"), ("openSeq", "열림 seq"),
                              ("closeSeq", "닫힘 seq"), ("enterSeq", "진입 seq"), ("itemSeq", "물품 seq"),
                              ("drawSeq", "새 당김 seq"), ("afterCancelSeq", "취소 뒤 발사 seq"),
                              ("attackSeq", "적 공격 seq")):
        if field_name in entry:
            parts.append(f"{label}={entry[field_name]}")
    if "intervalMs" in entry:
        parts.append(f'{entry["intervalMs"]:g}ms')
    if "reason" in entry:
        parts.append(entry["reason"])
    return " ".join(parts)


def print_table(runs, findings, summary):
    print(f"1-2b V1 B2 실기 대조 · 선택 실행 {len(runs)}건")
    for run in runs:
        print(f'  {run["run"][:8]} · 사건 {run["events"]}건 · gap 사건 {sum(run["gaps"].values())}건')
    print("영역 | 항목 | 결과 | 개수 | 이유와 근거")
    for row in findings:
        refs = " / ".join(evidence_text(entry) for entry in row.evidence[:4])
        extra = f" 외 {len(row.evidence) - 4}개" if len(row.evidence) > 4 else ""
        evidence = f" · {refs}{extra}" if refs else ""
        print(f"{row.area} | {row.item} | {row.status} | {row.count} | {row.reason}{evidence}")
    print("합계 · " + counts_text(summary))


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("store", nargs="?", type=Path, metavar="저장소")
    parser.add_argument("--run-file", type=Path, nargs="+", action="extend", metavar="JSONL")
    parser.add_argument("--since", type=since_arg, metavar="ISO", help="이 시각 이후에 시작한 실행 (경계 포함)")
    parser.add_argument("--run", "--runs", type=run_id_arg, nargs="+", action="extend", metavar="runId")
    parser.add_argument("--health", type=Path, metavar="health.json")
    parser.add_argument("--log", type=Path, metavar="TulliusNovelist.log")
    parser.add_argument("--trace", type=Path, metavar="JSONL")
    parser.add_argument("--json", action="store_true", help="전체 근거와 판정을 JSON으로 출력")
    args = parser.parse_args()
    if (args.store is None) == (args.run_file is None):
        parser.error("저장소 또는 --run-file 중 하나가 필요합니다")

    runs, starts, errors, unreadable = read_runs(args)
    findings = list(findings_for(runs, starts, args, unreadable))
    if errors:
        findings.insert(0, Finding("입력", "기록 구조", ANOMALY, len(errors), "실행 파일 또는 저장소 구조 오류",
                                   [{"reason": error} for error in errors]))
    run_summary = [{"run": run.id, "at": run.header["at"], "events": len(run.events), "gaps": dict(run.gaps)}
                   for run in runs]
    summary = dict.fromkeys((PASS, UNSEEN, ANOMALY, UNAVAILABLE), 0)
    for row in findings:
        summary[row.status] += 1
    if args.json:
        print(json.dumps({"runs": run_summary, "results": [vars(row) for row in findings], "summary": summary},
                         ensure_ascii=False, allow_nan=False))
    else:
        print_table(run_summary, findings, summary)
    return 2 if args.run_file is not None and unreadable else int(summary[ANOMALY] > 0)


if __name__ == "__main__":
    sys.exit(main())
