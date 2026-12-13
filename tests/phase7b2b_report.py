"""Summarize Release paired blocks from the Windows Phase 7B.2B qualification CSV."""

import csv
import math
from collections import defaultdict
from pathlib import Path
from statistics import median
import sys


BUILDS = ("protected_us", "guard_us", "combined_us")
groups = defaultdict(list)

def segment(source, block):
    if source == 4:
        return "cold" if block < 40 else "excite" if block < 64 else "post-excitation"
    if source >= 5:
        if block == 192:
            return "reprepare"
        if block in (8,64,127,149):
            return "change boundary"
        if 88 <= block < 124:
            return "Drive/FQ/Mix automation"
        return "transition/steady"
    return "sustained" if source == 0 else "pluck"


with Path(sys.argv[1]).open(encoding="utf-8-sig", newline="") as stream:
    for row in csv.DictReader(stream):
        bits, frames, factor, branches, source, instances, repeat, block = (
            int(row[key]) for key in ("bits","frames","factor","branches","source","instances","repeat","block"))
        scenario = (bits, frames, factor, source, instances, segment(source,block))
        groups[scenario,branches].append(row)

print("bits,frames,factor,source,instances,segment,branches,build,n,median_us,increment_us,p95_us,max_us,misses")
for (scenario,branches), rows in sorted(groups.items()):
    idle = groups.get((scenario,0), [])
    for build in BUILDS:
        timings = sorted(float(row[build]) for row in rows)
        baseline = median(float(row[build]) for row in idle) if idle else None
        increment = "" if baseline is None else f"{median(timings)-baseline:.2f}"
        misses = sum(float(row[build]) > float(row["deadline_us"]) for row in rows)
        print(*scenario, branches, build.removesuffix("_us"), len(timings), f"{median(timings):.2f}",
              increment, f"{timings[math.ceil(.95*len(timings))-1]:.2f}", f"{timings[-1]:.2f}", misses, sep=",")
