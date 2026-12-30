#!/usr/bin/env python3
"""function_order.py <function-order.txt> <what>=<recording.profraw>...: the program's order file, from the recordings of
the compiler's profile (tools/profile_raw.py); what: campaign, multiplayer or menu.

The functions that run in every kind of game come first, in groups by how often: the busiest lie together, on few pages.
Then what only a campaign level ran, then what only multiplayer or the menu did: the console's pager has each out of
memory while the other plays (src/nx_pager.c). Within a group the link keeps each file's functions together. What the old
file names and no recording has is kept with those that seldom run. (--test: its own check)"""
import os
import re
import subprocess
import sys

from order_sections import groups, plain

GROUPS = (("a", "the busiest: 80% of all that ran"), ("b", "to 97%"), ("c", "to 99.95%"), ("d", "the others"),
          ("e", "campaign only, to 99.95%"), ("f", "campaign only, the others"), ("g", "multiplayer or the menu only"))
SHARES = (("a", 0.80), ("b", 0.97), ("c", 0.9995))


def counts(shown):
    """llvm-profdata show --all-functions --counts: function -> how often its blocks ran, those that did"""
    ran, name = {}, None
    for line in shown.splitlines():
        if m := re.match(r"  (\S.*):$", line):
            file, _, function = m[1].rpartition(";")
            name = (file + ";" if file else "") + plain(function.lstrip("\1"))
        elif name and (m := re.match(r"    Block counts: \[(.*)\]", line)):
            if count := sum(map(int, re.findall(r"\d+", m[1]))):
                ran[name] = ran.get(name, 0) + count
    return ran


def order(recorded, old):
    """[(what, function -> count)], the old file's names -> function -> letter"""
    total, seen = {}, {}
    for what, ran in recorded:
        whole = sum(ran.values()) or 1
        for name, count in ran.items():
            total[name] = total.get(name, 0) + count / whole    # (a recording weighs as much as another)
            seen.setdefault(name, set()).add("campaign" if what == "campaign" else "other")
    letters, sum_all, run = {}, sum(total.values()), 0
    for name, count in sorted(total.items(), key=lambda item: (-item[1], item[0])):
        both = len(seen[name]) == 2
        letters[name] = next((letter for letter, share in SHARES if run < share * sum_all), "d") if both else \
            "g" if "campaign" not in seen[name] else "e" if run < 0.9995 * sum_all else "f"
        run += count
    bare = {name.split(";")[-1] for name in letters}
    letters.update((name, "d") for name in old if name.split(";")[-1] not in bare)
    return letters


def test():
    shown = "Counters:\n  \1_busy:\n    Hash: 0x1\n    Block counts: [90, 5]\n  a.c;_rare:\n    Block counts: [0, 1]\n  _no:\n    Block counts: [0]\n"
    assert counts(shown) == {"busy": 95, "a.c;rare": 1}
    found = order([("campaign", {"busy": 95, "level": 1}), ("menu", {"busy": 9, "list": 1})], {"busy": "a", "gone": "e"})
    assert found == {"busy": "a", "level": "e", "list": "g", "gone": "d"}
    print("function_order: ok")


def main(path, *recordings):
    recorded = []
    for what, _, recording in (item.partition("=") for item in recordings):
        if what not in ("campaign", "multiplayer", "menu"):
            raise SystemExit(f"campaign, multiplayer or menu, not {what}")
        shown = subprocess.run(["llvm-profdata", "show", "--all-functions", "--counts", recording], check=True,
                               capture_output=True, encoding="latin1").stdout
        recorded.append((what, counts(shown)))
    old = {}
    if os.path.exists(path):
        with open(path) as file:
            old = groups(file)
    letters = order(recorded, old)
    with open(path, "w", newline="\n") as file:
        for letter, title in GROUPS:
            names = sorted(name for name, group in letters.items() if group == letter)
            file.write(f"# {letter} {title}\n" + "".join(name + "\n" for name in names))
            print(f"{letter} {title}: {len(names)}")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else main(*sys.argv[1:])
