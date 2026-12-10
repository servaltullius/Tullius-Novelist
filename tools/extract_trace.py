"""Turn a stage 0 probe record into an anonymous save/load signal trace for the recorder tests.

Usage: python tools/extract_trace.py <TulliusNovelistProbe-*.jsonl> [<out.trace>]

Only the signals that drive the recorder's state machine are kept (SKSE messages, co-save
callbacks, main menu and loading screen). Save names, save IDs and thread IDs are replaced by
S1, U1, T1 in order of appearance, so a trace holds nothing about the player or the character.

Output: UTF-8, LF, one signal per line, tab-separated: <ms> <thread> <signal> [arguments]
  preload <save>           kPreLoadGame (the name keeps the ".ess" the game sends)
  postload ok|fail         kPostLoadGame
  newgame                  kNewGame
  savegame <save>          kSaveGame (the game sends no ".ess" here)
  delete <save>            kDeleteGame
  revert                   co-save revert callback
  csload <id>|-            co-save load callback ("-": the save has no probe record)
  cssave <id> <parent>|- ok|fail   co-save save callback
  menu main|loading open|close
  start load|newGame|world the probe's own decision that a game started
"""
import json
import sys

MENUS = {"Main Menu": "main", "Loading Menu": "loading"}


class Names:
    def __init__(self, prefix):
        self.prefix = prefix
        self.seen = {}

    def get(self, value):
        return self.seen.setdefault(value, f"{self.prefix}{len(self.seen) + 1}")


def save_name(names, value):
    stem = value[:-4] if value.lower().endswith(".ess") else value
    return names.get(stem) + value[len(stem):]


def save_id(names, value):
    return "-" if value in (None, "0x0") else names.get(value)


def extract(path):
    saves, ids, threads = Names("S"), Names("U"), Names("T")
    version, out = None, []
    with open(path, encoding="utf-8", errors="replace") as f:
        for text in f:
            if not text.startswith(('{"ev":"skse.', '{"ev":"cosave.', '{"ev":"session.start', '{"ev":"menu"', '{"ev":"probe.start')):
                continue
            j = json.loads(text)
            ev = j["ev"]
            if ev == "probe.start":
                version = j.get("probeVersion", "0.0.1")
                continue
            sig = None
            if ev == "skse.message":
                kind = j["type"]
                if kind in ("PreLoadGame", "SaveGame", "DeleteGame"):
                    sig = [{"PreLoadGame": "preload", "SaveGame": "savegame", "DeleteGame": "delete"}[kind],
                           save_name(saves, j.get("save", ""))]
                elif kind == "PostLoadGame":
                    sig = ["postload", "ok" if j.get("success") else "fail"]
                elif kind == "NewGame":
                    sig = ["newgame"]
            elif ev == "cosave.revert":
                sig = ["revert"]
            elif ev == "cosave.load":
                sig = ["csload", "-" if j.get("noRecord") else save_id(ids, j.get("saveId"))]
            elif ev == "cosave.save":
                sig = ["cssave", save_id(ids, j.get("saveId")), save_id(ids, j.get("parentId")),
                       "ok" if j.get("writeOk") else "fail"]
            elif ev == "session.start":
                sig = ["start", j["by"]]
            elif ev == "menu" and j.get("name") in MENUS:
                sig = ["menu", MENUS[j["name"]], "open" if j.get("opening", j.get("open")) else "close"]
            if sig:
                out.append((j["ms"], threads.get(j["tid"]), sig))
    # Two threads can queue their lines up to a few hundredths of a ms out of order.
    out.sort(key=lambda x: x[0])
    return version, out


def main(argv):
    if len(argv) not in (2, 3):
        sys.stderr.write(__doc__)
        return 2
    version, signals = extract(argv[1])
    text = f"# tn-trace 1, probe {version}\n" + "".join(
        f"{ms:.3f}\t{tid}\t" + "\t".join(sig) + "\n" for ms, tid, sig in signals)
    if len(argv) == 3:
        with open(argv[2], "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
