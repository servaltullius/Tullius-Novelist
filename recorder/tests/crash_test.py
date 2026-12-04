"""Kill the real writer process and compare its remaining file to the child's input."""
import argparse
import json
from pathlib import Path
from queue import Empty, Queue
import random
import struct
import subprocess
from threading import Thread
import time
import zlib


def collect(output, inbox):
    for line in output:
        inbox.put(line.rstrip())
    inbox.put(None)


def crash(exe, store, mode, event, delay):
    wanted = {"half": {"HALF"}, "save": {"SAVE", "BLOCK"}, "random": {f"EVENT {event}"}}[mode]
    point = None
    with subprocess.Popen([exe, "--crash-child", store, mode], stdout=subprocess.PIPE,
                          text=True, encoding="ascii") as child:
        inbox = Queue()
        reader = Thread(target=collect, args=(child.stdout, inbox), daemon=True)
        reader.start()
        try:
            while wanted or point is None:
                marker = inbox.get(timeout=10)
                if marker is None:
                    raise ValueError("child exited before reaching the kill site")
                if marker.startswith("POINT "):
                    _, text, encoded = marker.split()
                    data = bytes.fromhex(encoded)
                    character, run, cutoff = struct.unpack_from("<16s16sQ", data)
                    if len(data) != 232 or not any(character) or not any(run) or any(data[40:]):
                        raise ValueError("child sent an invalid co-save")
                    if text != f"{run.hex()}:{cutoff}":
                        raise ValueError("saved point does not match co-save bytes")
                    point = text
                wanted.discard(marker)
            time.sleep(delay)
        except Empty as error:
            raise ValueError(f"timed out waiting for {wanted}") from error
        finally:
            child.kill()
            child.wait(timeout=10)
            reader.join(timeout=10)

    files = list(store.glob("runs/*/*.jsonl"))
    if len(files) != 1:
        raise ValueError(f"expected one run file, found {len(files)}")
    *whole, partial = files[0].read_bytes().split(b"\n")
    if bool(partial) != (mode == "half"):
        # Random termination can catch a WriteFile in flight.
        if mode != "random":
            raise ValueError(f"unexpected partial line state for {mode}")
    run, cutoff = point.split(":")
    count = 0
    for i, line in enumerate(whole):
        prefix, crc = line.rsplit(b',"crc":', 1)
        if crc != f'"{zlib.crc32(prefix):08x}"}}'.encode("ascii"):
            raise ValueError(f"invalid retained CRC on line {i + 1}")
        row = json.loads(line)
        if i == 0:
            if row["k"] != "run" or row["run"] != run or row["character"] != character.hex():
                raise ValueError("run is inconsistent with the co-save")
        elif row["k"] == "ev":
            count += 1
            if row["seq"] != count or row["t"] != "level" or row["d"] != {"value": count}:
                raise ValueError("retained events are not a prefix of the child's input")
        elif row["k"] != "save" or row["cutoff"] > count:
            raise ValueError("unexpected record in the retained prefix")
    if not whole or count > 64 or (mode != "random" and count != 1):
        raise ValueError(f"unexpected retained event count {count} for {mode}")
    return point, count < int(cutoff)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True)
    rng = random.Random(0x544E564C)
    incomplete = 0
    with (args.output / "points.tsv").open("w", encoding="ascii") as points:
        for i in range(102):
            mode = "save" if i == 100 else "half" if i == 101 else "random"
            name = f"{mode}-{i:03}"
            point, gap = crash(args.exe.resolve(), args.output / name, mode, rng.randint(5, 59),
                               rng.uniform(0, 0.004) if mode == "random" else 0)
            points.write(f"{name}\t{point}\t{2 if gap else 0}\n")
            incomplete += gap
    print(f"condition 5: 100 randomized kills + save callback + half line, all retained prefixes match; "
          f"{incomplete} co-save points have a missing tail")


if __name__ == "__main__":
    main()
