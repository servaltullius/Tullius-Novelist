"""Report recorder costs and frame times from a TulliusNovelist trace."""
import argparse
from bisect import bisect_right
from collections import defaultdict
from itertools import chain
import json
from pathlib import Path
import sys

from menu_trace import CACHE_FIELDS, SUB_FIELDS, TRACE_TAIL_NOTE, is_preempted, nearest_rank, preemption_times


EXCLUDED = "파일 쓰기 스레드는 측정하지 않습니다. animDrain은 개별 지표에 표시하며 프레임 합계와 프레임 관련 호출 수에서 제외합니다."
METRIC_COST_NOTE = "metric별 기록기 몫은 중첩 자식 시간을 포함하므로 서로 더하지 마세요."
EXCLUDED_LABEL = "제외(원본 함수 구간, 그 안의 콜백과 하위 호출 포함)"
DROP_WINDOW_UNCOVERED = "유실 확인 불가: 구간 끝 뒤 상태 줄 없음"
DROP_STATUS_ORDER = "유실 확인 불가: 상태 줄 QPC 역순"
DAMAGE_STAGES = ("filterNs", "observeNs", "checkNs", "healthNs", "evaluateNs", "bodyNs", "recordNs")


def distribution(values, *, percentiles=(50, 99), suffix="Ns"):
    ordered = sorted(values)
    n = len(ordered)
    if not n:
        return None
    result = {"n": n}
    for percentile in percentiles:
        result[f"p{percentile}{suffix}"] = ordered[nearest_rank(n, percentile) - 1]
    result[f"max{suffix}"] = ordered[-1]
    return result


def damage_stage_stats(rows, preempted, judged):
    groups = defaultdict(lambda: defaultdict(list))
    for row, hit, ok in zip(rows, preempted, judged):
        if "recordAttempted" not in row:
            continue  # Older traces have only the total hook time.
        attempted = row["recordAttempted"]
        sub = row["sub"]
        if type(attempted) is not bool or not isinstance(sub, dict):
            raise ValueError("잘못된 damage recordAttempted 또는 sub")
        fields = [(field, row[field]) for field in DAMAGE_STAGES]
        fields.extend((f"sub.{field}", sub[field]) for field in SUB_FIELDS)
        fields.extend((f"sub.{field}", sub[field]) for field in CACHE_FIELDS if field in sub)
        if any(type(value) is not int for _, value in fields):
            raise ValueError("잘못된 damage 단계 시간 또는 횟수")
        group = groups["recordAttempted" if attempted else "noRecordAttempt"]
        hook_ns = row["durNs"] - row["excludedNs"]
        group["hookNs"].append(hook_ns)
        steady = group["steadyHookNs"]
        # Without cycles the call cannot be judged, so it stays out of the steady figure.
        if ok and not hit:
            steady.append(hook_ns)
        for field, value in fields:
            group[field].append(value)
    return {
        name: {field: distribution(samples, percentiles=(50, 90, 99), suffix="") for field, samples in group.items()}
        for name, group in groups.items()
    }


def read_trace(path):
    calls, markers = [], []
    statuses = []
    truncated_tail = False
    with path.open("rb") as source:
        header = json.loads(source.readline().decode("utf-8-sig"))
        if header.get("type") != "header" or header.get("schema") != 1:
            raise ValueError("지원하지 않는 trace 스키마")
        if header["mode"] not in ("recorder", "framesOnly") or header["qpcHz"] <= 0:
            raise ValueError("잘못된 mode 또는 qpcHz")
        for number, line in enumerate(source, 2):
            if not line.strip():
                continue
            if not line.endswith(b"\n"):
                truncated_tail = True
                break
            try:
                row = json.loads(line.decode("utf-8"))
                kind = row["type"]
                if kind == "call":
                    if not 0 <= row["excludedNs"] <= row["durNs"] or row["depth"] < 0:
                        raise ValueError("잘못된 호출 시간 또는 depth")
                    calls.append(row)
                elif kind == "frame":
                    # Earlier unified traces have no frame number. Their calls are still usable.
                    frame = row.get("frame", 0)
                    if "frame" in row and (type(frame) is not int or frame <= 0):
                        raise ValueError("잘못된 frame 번호")
                    markers.append((row["qpc"], frame))
                elif kind == "status":
                    statuses.append(row)
                else:
                    raise ValueError(f"알 수 없는 줄 종류 {kind!r}")
            except (KeyError, TypeError, ValueError) as error:
                raise ValueError(f"{number}번째 줄: {error}") from error
    return header, calls, markers, statuses, truncated_tail


def in_window(qpc, window):
    return window is None or window[0] <= qpc < window[1]


def frame_times(markers, calls, qpc_hz, window):
    markers = sorted(markers)
    starts = [qpc for qpc, _ in markers]
    durations, totals = [], [None] * max(0, len(markers) - 1)
    gap_indices = set()
    has_contained_interval = False
    for index, ((start, frame), (end, next_frame)) in enumerate(zip(markers, markers[1:])):
        consecutive = frame > 0 and next_frame == frame + 1
        fits = in_window(start, window) and (window is None or end <= window[1])
        has_contained_interval |= fits
        if consecutive and fits:
            durations.append((end - start) * 1_000_000_000 / qpc_hz)
            totals[index] = 0
        elif not consecutive and (window is None or start < window[1] and window[0] < end):
            gap_indices.add(index)

    outside = 0
    gap_calls = 0
    contributing = False
    for row in calls:
        if row["metric"] == "animDrain":
            continue
        index = bisect_right(starts, row["qpc"]) - 1
        if index in gap_indices:
            gap_calls += 1
        elif 0 <= index < len(totals) and totals[index] is not None:
            if row["depth"] == 0:
                totals[index] += row["durNs"] - row["excludedNs"]
                contributing = True
        elif in_window(row["qpc"], window):
            outside += 1

    reason = None
    frames = distribution(durations)
    if frames is not None:
        frames["meanNs"] = sum(durations) / len(durations)
    elif not markers:
        reason = "프레임 표식 없음"
    elif len(markers) == 1:
        reason = "프레임 표식 1개로 구간을 만들 수 없음"
    elif not has_contained_interval:
        reason = "분석 구간에 완전히 들어가는 프레임 표식 쌍 없음"
    else:
        reason = "연속 프레임 번호를 가진 표식 쌍 없음"
    recorder = distribution(total for total in totals if total is not None) if contributing else None
    recorder_reason = None if recorder else reason or "프레임 합계에 포함되는 호출 표본 0"
    return dict(frames=frames, frameReason=reason, recorderPerFrame=recorder, recorderFrameReason=recorder_reason,
                markerCount=sum(in_window(qpc, window) for qpc in starts), outsideCalls=outside,
                skippedFrameIntervals=len(gap_indices), skippedFrameCalls=gap_calls)


def call_drops(statuses, window, started_qpc):
    if not statuses:
        return None, None, DROP_WINDOW_UNCOVERED if window is not None else "유실 확인 불가: 상태 줄 없음"
    sample_ends = [row.get("qpc") for row in statuses]
    observed_ends = [qpc for qpc in sample_ends if qpc is not None]
    if any(current < previous for previous, current in zip(observed_ends, observed_ends[1:])):
        return None, None, DROP_STATUS_ORDER
    counts = [row["dropped"] - row["droppedFrames"] for row in statuses]
    total = max(counts)
    if window is None:
        return total, "file", None

    start, end = window
    sample_starts = [row.get("dropSampleStartQpc") for row in statuses]
    if not any(qpc is not None and qpc >= end for qpc in sample_starts):
        return None, None, DROP_WINDOW_UNCOVERED
    if None in sample_starts or None in sample_ends:
        return None, None, "유실 확인 불가: 상태 줄의 유실 표본 시각 없음"
    previous_sample_start = started_qpc
    previous_count = 0
    in_range = 0
    file_scope = False
    for sample_start, sample_end, count in zip(sample_starts, sample_ends, counts):
        if sample_start > sample_end or (previous_sample_start is not None and sample_start < previous_sample_start):
            return None, None, DROP_STATUS_ORDER
        delta = count - previous_count
        # An increment happened between these two snapshots. If it can straddle a
        # window edge, the file cannot tell how many of those drops were in range.
        if delta < 0:
            file_scope = True
        elif delta and sample_end >= start and (previous_sample_start is None or previous_sample_start < end):
            if previous_sample_start is None or previous_sample_start < start or sample_end >= end:
                file_scope = True
            else:
                in_range += delta
        previous_sample_start, previous_count = sample_start, count
    if file_scope:
        return total, "file", None
    return in_range, "window", None


def file_qpc_bounds(header, calls, markers, statuses):
    ticks = chain((header.get("startedQpc"),), (row["qpc"] for row in calls),
                  (qpc for qpc, _ in markers), (row.get("qpc") for row in statuses))
    first = last = None
    for qpc in ticks:
        if qpc is not None:
            first = qpc if first is None else min(first, qpc)
            last = qpc if last is None else max(last, qpc)
    return first, last


def summarize(path, window=None):
    header, all_calls, markers, statuses, truncated_tail = read_trace(path)
    calls = [row for row in all_calls if in_window(row["qpc"], window)]
    groups = defaultdict(list)
    for row in calls:
        groups[row["metric"]].append(row)
    metrics = {}
    damage = {}
    known_metrics = set(header.get("metrics", ())) | groups.keys()
    for metric in sorted(known_metrics):
        rows = groups[metric]
        bounds = [preemption_times(row["durNs"], row["durNs"], row["cycles"], header["tscHz"])[1]
                  for row in rows]
        preempted = [is_preempted(row["durNs"], bound) for row, bound in zip(rows, bounds)]
        if metric == "damage":
            damage = damage_stage_stats(rows, preempted, [bound is not None for bound in bounds])
        metrics[metric] = dict(
            n=len(rows), recorder=distribution(row["durNs"] - row["excludedNs"] for row in rows),
            # 9.10: the steady figure leaves out calls the analyzer judges preempted.
            steady=distribution(row["durNs"] - row["excludedNs"] for row, hit in zip(rows, preempted) if not hit),
            excluded=distribution(row["excludedNs"] for row in rows if row["excludedNs"] > 0),
            preempted=sum(preempted),
            preemptionSamples=sum(bound is not None for bound in bounds),
            noCycles=sum(row["cycles"] is None for row in rows))
    qpc_hz = header["qpcHz"]
    frame_report = frame_times(markers, all_calls, qpc_hz, window)
    dropped, drop_scope, drop_reason = call_drops(statuses, window, header.get("startedQpc"))
    if dropped:
        frame_report.update(recorderPerFrame=None, recorderFrameReason=f"호출 유실 {dropped}")
    elif drop_reason and window is not None:
        frame_report.update(recorderPerFrame=None, recorderFrameReason=drop_reason)
    start, end = window if window is not None else file_qpc_bounds(header, all_calls, markers, statuses)
    seconds = (end - start) / qpc_hz if start is not None else None
    report = dict(path=str(path), mode=header["mode"], runtime=header["runtime"], frameHook=header["frameHook"],
                  excluded=EXCLUDED, metrics=metrics, **frame_report,
                  window=window, windowSeconds=seconds, windowNote="구간 미지정" if window is None else None,
                  callDrops=dropped, callDropScope=drop_scope, callDropReason=drop_reason,
                  status=statuses[-1] if statuses else None, truncatedTail=truncated_tail)
    if damage:
        report["damageStages"] = damage
    return report


def compare(baseline, recorder):
    if (baseline["mode"], recorder["mode"]) != ("framesOnly", "recorder"):
        raise ValueError("--compare에는 framesOnly 파일과 recorder 파일을 순서대로 지정")
    for report in (baseline, recorder):
        if report["window"] is not None and report["callDropReason"]:
            return dict(reason=report["callDropReason"])
    base_drops, recorder_drops = baseline["callDrops"], recorder["callDrops"]
    if base_drops is not None and recorder_drops is not None:
        dropped = base_drops + recorder_drops
        if dropped:
            return dict(reason=f"호출 유실 {dropped}")
    if baseline["runtime"] != recorder["runtime"]:
        return dict(reason=f"런타임 불일치 {baseline['runtime']} / {recorder['runtime']}")
    for report in (baseline, recorder):
        status = report["frameHook"]["status"]
        if status != "installed":
            return dict(reason=f"{report['mode']}: frameHook={status}")
        if report["frames"] is None:
            return dict(reason=f"{report['mode']}: {report['frameReason']}")
    for report in (baseline, recorder):
        if report["callDropReason"]:
            return dict(reason=report["callDropReason"])
    base, measured = baseline["frames"], recorder["frames"]
    if base["meanNs"] == 0:
        return dict(reason="framesOnly의 평균 프레임 시간이 0")
    return dict(meanDifferencePct=(measured["meanNs"] - base["meanNs"]) / base["meanNs"] * 100,
                p99DifferenceMs=(measured["p99Ns"] - base["p99Ns"]) / 1_000_000, reason=None)


def values(stats, divisor):
    return " ".join(f"{label}={stats[key] / divisor:.3f}" for label, key in
                    (("p50", "p50Ns"), ("p99", "p99Ns"), ("max", "maxNs")))


def print_frames(report):
    frames = report["frames"]
    count = frames["n"] if frames else 0
    window = report["window"]
    interval = f"구간 [{window[0]}, {window[1]}) QPC" if window else "구간 미지정 (파일 QPC 범위)"
    seconds = report["windowSeconds"]
    length = f"{seconds:.6f}초" if seconds is not None else "길이 판정 불가"
    print(f"{interval}, {length}, 프레임 {count}개 (표식 {report['markerCount']}개)")
    if frames:
        print(f"프레임 시간 (ms) 평균={frames['meanNs'] / 1_000_000:.3f} {values(frames, 1_000_000)}")
    else:
        print(f"프레임 시간 판정 불가 ({report['frameReason']})")
    print(f"연속 프레임 번호를 확인할 수 없는 구간 {report['skippedFrameIntervals']}개, "
          f"그 구간의 호출 {report['skippedFrameCalls']}개")


def print_source(report):
    print(f"{report['path']} ({report['mode']}, {report['runtime']}, frameHook={report['frameHook']['status']})")
    status = report["status"]
    if status is None:
        print("버린 수 판정 불가 (상태 줄 없음)")
    else:
        print(f"마지막 상태의 버린 수 {status['dropped']} (프레임 표식 {status['droppedFrames']}, "
              f"미기록 예약 {status['pending']})")
    if report["callDrops"] is None:
        print(f"호출 유실 모름 ({report['callDropReason']})")
    else:
        basis = "파일 전체 기준" if report["callDropScope"] == "file" else "분석 구간 기준"
        print(f"호출 유실 {report['callDrops']}개 ({basis})")
    if report["window"] is None:
        print("유실 확인은 마지막 상태 줄까지")
    if report["truncatedTail"]:
        print("파일 끝의 미완성 줄을 제외했습니다.")


def print_damage_stages(groups):
    paths = (("recordAttempted", "RecordEvent 호출"), ("noRecordAttempt", "RecordEvent 미호출"))
    for name, label in paths:
        if name not in groups:
            continue
        fields = groups[name]
        print(f"\ndamage 단계 ({label}, n={fields['hookNs']['n']})")
        print(f"{'단계':<24} {'단위':<5} {'p50':>10} {'p90':>10} {'p99':>10} {'max':>10}")
        for field, stats in fields.items():
            if stats is None:
                print(f"{field:<24} 선점 제외, n=0")
                continue
            timed = field.endswith("Ns")
            divisor, unit = (1000, "µs") if timed else (1, "회")
            columns = "".join(f"{stats[key] / divisor:>10.3f}" for key in ("p50", "p90", "p99", "max"))
            note = "  알림 생략 표본은 0" if field == "sub.notifyNs" else ""
            if field == "steadyHookNs":
                note = f"  선점 제외, 판정한 표본 n={stats['n']}/{fields['hookNs']['n']}"
            print(f"{field:<24} {unit:<5}{columns}{note}")
    if groups:
        print()


def print_report(report):
    print_source(report)
    if not report["metrics"]:
        print("기록기 호출 판정 불가 (표본 0)")
    for metric, stats in report["metrics"].items():
        if not stats["n"]:
            print(f"{metric} n=0 판정 불가 (표본 0) | noCycles={stats['noCycles']}")
            continue
        excluded = stats["excluded"]
        excluded_text = (f"n={excluded['n']} {values(excluded, 1000)}" if excluded
                         else "판정 불가 (제외 시간 표본 0)")
        preemption = (f"{stats['preempted']}/{stats['preemptionSamples']}" if stats["preemptionSamples"]
                      else "판정 불가 (사이클 표본 없음)")
        steady = stats["steady"]
        steady_text = f"{values(steady, 1000)}" if steady else "판정 불가 (모두 선점)"
        print(f"{metric} n={stats['n']} 기록기 (µs) {values(stats['recorder'], 1000)} "
              f"| 선점 뺌 (µs) {steady_text} | {EXCLUDED_LABEL} (µs) {excluded_text} "
              f"| 선점 {preemption} | noCycles={stats['noCycles']}")
    print_damage_stages(report.get("damageStages", {}))
    print_frames(report)
    total = report["recorderPerFrame"]
    if total:
        print(f"프레임당 기록기 합계 (ms) {values(total, 1_000_000)}")
    elif report["recorderFrameReason"].startswith(("호출 유실 ", "유실 확인 불가:")):
        print(f"프레임당 기록기 합계 판정 불가({report['recorderFrameReason']})")
    else:
        print(f"프레임당 기록기 합계 판정 불가 ({report['recorderFrameReason']})")
    print(f"프레임 밖 호출 {report['outsideCalls']}개")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", nargs="?", type=Path)
    parser.add_argument("--compare", nargs=2, type=Path, metavar=("FRAMES_ONLY", "RECORDER"))
    parser.add_argument("--window", nargs=2, type=int, metavar=("START", "END"), help="single trace QPC interval [START, END)")
    parser.add_argument("--base-window", nargs=2, type=int, metavar=("START", "END"), help="baseline QPC interval")
    parser.add_argument("--recorder-window", nargs=2, type=int, metavar=("START", "END"), help="recorder QPC interval")
    parser.add_argument("--json", action="store_true", help="output machine-readable JSON")
    args = parser.parse_args()
    if bool(args.trace) == bool(args.compare):
        parser.error("specify one trace or --compare FRAMES_ONLY RECORDER")
    if (args.compare and args.window) or (args.trace and (args.base_window or args.recorder_window)):
        parser.error("use --window for a single trace or --base-window/--recorder-window with --compare")
    for window in (args.window, args.base_window, args.recorder_window):
        if window is not None and window[0] >= window[1]:
            parser.error("a window requires START < END")
    try:
        if args.compare:
            baseline = summarize(args.compare[0], args.base_window)
            recorder = summarize(args.compare[1], args.recorder_window)
            diff = compare(baseline, recorder)
            if args.json:
                print(json.dumps(dict(baseline=baseline, recorder=recorder, comparison=diff), allow_nan=False))
            else:
                print(TRACE_TAIL_NOTE)
                print(EXCLUDED)
                print(METRIC_COST_NOTE)
                for report in (baseline, recorder):
                    print_source(report)
                    print_frames(report)
                if diff["reason"] and diff["reason"].startswith(("호출 유실 ", "유실 확인 불가:")):
                    print(f"프레임 시간 비교 판정 불가({diff['reason']})")
                elif diff["reason"]:
                    print(f"프레임 시간 비교 판정 불가 ({diff['reason']})")
                else:
                    print(f"프레임 시간 차이 평균={diff['meanDifferencePct']:+.3f}% "
                          f"p99={diff['p99DifferenceMs']:+.3f} ms")
        else:
            report = summarize(args.trace, args.window)
            if args.json:
                print(json.dumps(report, allow_nan=False))
            else:
                print(TRACE_TAIL_NOTE)
                print(EXCLUDED)
                print(METRIC_COST_NOTE)
                print_report(report)
    except (AttributeError, KeyError, OSError, TypeError, ValueError) as error:
        print(f"{args.trace or ', '.join(map(str, args.compare))}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
