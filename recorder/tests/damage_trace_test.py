"""Check the damage stage trace produced by a TN_MENU_TRACE recorder_core_test."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


REPORT = Path(__file__).resolve().parents[2] / "tools/trace_report.py"
STAGES = {"filterNs", "observeNs", "checkNs", "healthNs", "evaluateNs", "bodyNs", "recordNs"}
SUB = {"entityNs", "entityCount", "keyFileNs", "keyFormatNs", "nameNs", "copyCount", "copyNs",
       "emitBodyNs", "gameDaysNs", "recordPreNs", "recordLockNs", "recordLockedNs", "notifyNs", "recordPostNs",
       "entityCacheHits", "entityCacheMisses"}


def report(path, *options):
    result = subprocess.run([sys.executable, "-B", "-X", "utf8", REPORT, path, *options],
                            check=True, capture_output=True, encoding="utf-8")
    return result.stdout


def verify(path):
    header, attempted, inactive = map(json.loads, path.read_text(encoding="utf-8").splitlines())
    for row, expected_flag in ((attempted, True), (inactive, False)):
        if row["metric"] != "damage" or row["recordAttempted"] is not expected_flag:
            raise ValueError(f"unexpected damage path: {row}")
        if not STAGES <= row.keys() or row["sub"].keys() != SUB or row["bodyNs"] != row["sub"]["emitBodyNs"]:
            raise ValueError(f"incorrect damage stage fields: {row}")

    actual = json.loads(report(path, "--json"))["damageStages"]
    all_fields = {"hookNs", "steadyHookNs", *STAGES, *(f"sub.{field}" for field in SUB)}
    if actual.keys() != {"recordAttempted", "noRecordAttempt"} or any(
            group.keys() != all_fields for group in actual.values()):
        raise ValueError(f"missing stage distributions: {actual}")
    for name, row in (("recordAttempted", attempted), ("noRecordAttempt", inactive)):
        for field in ("entityCount", "entityCacheHits", "entityCacheMisses"):
            count = row["sub"][field]
            if actual[name][f"sub.{field}"] != dict(n=1, p50=count, p90=count, p99=count, max=count):
                raise ValueError(f"incorrect {field} distribution: {actual[name]}")
        if actual[name]["sub.notifyNs"] != dict(n=1, p50=0, p90=0, p99=0, max=0):
            raise ValueError(f"unexpected notification in low-pressure damage trace: {actual[name]}")

    # Add distinct values so p90 cannot be satisfied by p50 or p99, and
    # include both window edges, an earlier-schema row, and a skip row.
    calls = [dict(attempted, qpc=100 + i, filterNs=i * 1_000, durNs=i * 1_000 + attempted["durNs"])
             for i in range(12)]
    calls.extend([dict(inactive, qpc=105), dict(inactive, qpc=105, metric="damage.skip"),
                  dict(type="call", metric="damage", qpc=105, durNs=50, excludedNs=0, cycles=None, depth=0)])
    with TemporaryDirectory(dir=path.resolve().parent) as output:
        window_trace = Path(output) / "window.jsonl"
        window_trace.write_text("".join(f"{json.dumps(row)}\n" for row in [header, *calls]), encoding="utf-8")
        result = json.loads(report(window_trace, "--window", "101", "111", "--json"))
        groups = result["damageStages"]
        expected = dict(n=10, p50=5_000, p90=9_000, p99=10_000, max=10_000)
        if groups["recordAttempted"]["filterNs"] != expected or groups["noRecordAttempt"]["recordNs"]["n"] != 1:
            raise ValueError(f"incorrect window or nearest-rank distribution: {groups}")
        if result["metrics"]["damage"]["n"] != 12 or result["metrics"]["damage.skip"]["n"] != 1:
            raise ValueError("legacy or skip call missing from the existing metric summary")
        display = report(window_trace, "--window", "101", "111")
        if not all(label in display for label in ("p90", "filterNs", "sub.notifyNs", "알림 생략 표본은 0",
                                                  "sub.entityCacheHits", "sub.entityCacheMisses", "RecordEvent 미호출")):
            raise ValueError(f"missing text report fields: {display}")
        steady_trace = Path(output) / "steady.jsonl"
        samples = [dict(inactive, qpc=100 + i, durNs=5_000, excludedNs=0, cycles=5_000) for i in range(1_000)]
        samples.extend(dict(attempted, qpc=1_100 + i, durNs=26_000, excludedNs=0, cycles=26_000) for i in range(9))
        samples.append(dict(attempted, qpc=1_109, durNs=100_000, excludedNs=0, cycles=26_000))
        steady_trace.write_text("".join(f"{json.dumps(row)}\n" for row in [dict(header, tscHz=1_000_000_000), *samples]),
                                encoding="utf-8")
        result = json.loads(report(steady_trace, "--json"))
        attempted_group = result["damageStages"]["recordAttempted"]
        inactive_group = result["damageStages"]["noRecordAttempt"]
        if (result["metrics"]["damage"]["steady"]["p99Ns"] != 5_000 or
                result["metrics"]["damage"]["preempted"] != 1 or attempted_group["hookNs"]["p99"] != 100_000 or
                attempted_group["steadyHookNs"] != dict(n=9, p50=26_000, p90=26_000, p99=26_000, max=26_000) or
                inactive_group["steadyHookNs"] != dict(n=1_000, p50=5_000, p90=5_000, p99=5_000, max=5_000)):
            raise ValueError(f"incorrect damage steady distributions: {result['damageStages']}")
        steady_lines = [line.split() for line in report(steady_trace).splitlines() if line.startswith("steadyHookNs")]
        if [line[2:6] for line in steady_lines] != [["26.000"] * 4, ["5.000"] * 4]:
            raise ValueError(f"missing steady damage percentiles in the text table: {steady_lines}")
    print("damage trace: 2 captured paths, all stage/sub fields present, QPC [101, 111) excludes both outside rows")
    print("sub.notifyNs: both captured paths have zero notification cost")
    print("filterNs (n=10) p50=5000 p90=9000 p99=10000 max=10000; legacy and skip rows stay in metric totals")
    print("damage steady p50/p99: RecordEvent called 26/26 us (n=9), skipped 5/5 us (n=1000); "
          "called p99 with preemption 100 us, overall steady p99 5 us")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    verify(parser.parse_args().trace)
