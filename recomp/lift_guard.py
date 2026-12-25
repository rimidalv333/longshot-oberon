"""(LF1, hookshot) After a lift with GAME_LIFT_FAST: every game patch the last good lift made is made again.

    python -I recomp/lift_guard.py <game-lift.log> [--write]

With registers and flags as C locals (recomp/guest_locals.py) a function keeps its context only where recomp/game_patches.py's
touches() or mentioned_addresses() say a patch changes it. A patch that finds its place across more than one function
could be missed by both, and then it is simply not made: most of our patches only print a WARNING for that, deep in the lift's
log. This compares the "game_patches: ..." lines of the lift's log with recomp/lift_guard.txt (made from a lift without locals,
the 2026-11-27 one): a patch named there and not now, or a count that fell ("at 2 function(s)", "3 frame counter(s)": summed
over the files) stops the build, naming it. A WARNING line from game_patches stops it too, but for one the good lift had as well (the
list holds those as they were). --write: the list made again from
this log (after a good lift without GAME_LIFT_FAST, when a patch is added or removed)."""
import collections
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LIST = os.path.join(HERE, "lift_guard.txt")
LINE = re.compile(r"^game_patches: (.*?)(?: in code_\w+\.c)?\s*$")
NUM = re.compile(r"\d+")
TAG = re.compile(r"\([^)]*\)")   # (a number in brackets is the patch's name, "(PG1)", not a count: the line is there once a file)


def read(log):
    """{the patch's line with its numbers as #: the numbers summed (or the lines counted, a line with none)}, warnings"""
    got, warn = collections.Counter(), []
    with open(log, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = LINE.match(line.rstrip("\n"))
            if not m:
                continue
            text = m.group(1)
            if text.startswith("WARNING"):
                warn.append(text)
                continue
            nums = [int(n) for n in NUM.findall(text)]
            got[NUM.sub("#", text)] += sum(nums) if nums else 1
    return got, warn


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    got, warn = read(sys.argv[1])
    if "--write" in sys.argv[2:]:
        with open(LIST, "w", encoding="utf-8", newline="\n") as f:
            f.write("# (recomp/lift_guard.py) the game's patches a good lift made: the line, then the count it must reach\n")
            for k in sorted(got):
                f.write("%s\t%d\n" % (k, got[k]))
            for w in sorted(set(warn)):
                f.write("%s\t0\n" % w)
        print("lift guard: %d patches written to %s" % (len(got), LIST))
        return
    want = {}
    with open(LIST, encoding="utf-8") as f:
        for line in f:
            if line.startswith("# (") or "\t" not in line:   # (a patch's own line may start with its count, a #)
                continue
            k, n = line.rstrip("\n").rsplit("\t", 1)
            if k.startswith("WARNING"):
                warn = [w for w in warn if w != k]   # (the good lift said it too)
                continue
            want[k] = int(n)
    # (the output size's line is per file: its places are counted by game_patches itself, which stops the lift if one is missing)
    # (a line with no number is printed once for each file holding the patch, and the files are cut by their cost, which the
    # locals change: present is enough there. A number is summed over the files: the same total whatever the cut)
    bad = ["%s: %d, was %d" % (k, got.get(k, 0), n) for k, n in sorted(want.items())
           if got.get(k, 0) < (n if "#" in TAG.sub("", k) else 1) and not k.startswith("output size")]
    if warn or bad:
        raise SystemExit("lift guard: the game's patches are not all made with GAME_LIFT_FAST (registers as C locals hid their "
                         "places):\n  " + "\n  ".join(warn + bad) +
                         "\nBuild with GAME_LIFT_FAST=0 (or A64_LOCAL_REGS=0 A64_LOCAL_FLAGS=0) and report the lines above.")
    print("lift guard: all %d of the game's patches made, as in the last good lift" % len(want))


if __name__ == "__main__":
    main()
