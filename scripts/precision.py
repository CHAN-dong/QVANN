#!/usr/bin/env python3
"""Check the nine schedules for Tables 4 and 5 and summarize measured query rows."""
import csv
from pathlib import Path
import statistics
import math

LEVELS = ("raw", "SQ4-raw", "SQ4-SQ6-raw", "SQ4-SQ8-raw", "SQ4-SQ6-SQ8-raw")
ROUTING = ("SQ2-SQ6-raw", "SQ4-SQ6-raw", "SQ8-raw", "SQ12-raw", "SQ16-raw", "raw")


def summarize(output: Path, queries: int, offset: int, repeats: int, budget: int):
    groups = {key: {} for key in dict.fromkeys(LEVELS + ROUTING)}
    expected = {(i, r) for i in range(offset, offset + queries) for r in range(repeats)}
    with (output / "precision.csv").open() as stream:
        for row in csv.DictReader(stream):
            name = row["schedule"]
            key = int(row["query"]), int(row["repeat"])
            if key in groups[name] or int(row["E"]) != budget or row["verified"] != "1":
                raise ValueError(f"Invalid trial for {name} {key}")
            values = tuple(int(row[k]) for k in ("hits", "candidates", "refined", "raw", "vo_bytes"))
            hits, c, refined, raw, size = values
            valid = (refined == 0 and raw == c) if name == "raw" else 10 <= raw <= refined <= c
            t = float(row["verify_ms"])
            if not valid or not 0 <= hits <= 10 or size <= 0 or not math.isfinite(t) or t < 0:
                raise ValueError(f"Invalid measurement for {name} {key}")
            groups[name][key] = (*values, t)
    summaries = {}
    for name, trials in groups.items():
        if trials.keys() != expected:
            raise ValueError("Missing trials for " + name)
        for (query, _), values in trials.items():
            if values[:-1] != trials[query, 0][:-1]:
                raise ValueError("Non-deterministic trial for " + name)
            if name.startswith("SQ4-") and values[:2] != groups["SQ4-raw"][query, 0][:2]:
                raise ValueError("Changing refinement altered SQ4 recall or candidate count")
        hits, c, refined, raw, size, time = zip(*trials.values())
        excluded = 10 * len(c)
        denom = sum(c) - excluded
        # Raw routes on all FP32 vectors. No non-result needs a further refinement.
        rho = sum(refined) - excluded if name != "raw" else 0
        summaries[name] = dict(schedule=name, E=budget, recall10_pct=10 * statistics.fmean(hits),
                               candidates=statistics.fmean(c), rho_pct=100 * rho / denom if denom else "",
                               raw_nonresult_pct=100 * (sum(raw)-excluded) / denom if denom else "",
                               vo_KB=statistics.fmean(size) / 1000, verify_ms=statistics.fmean(time))
    for table, keys in (("table4", LEVELS), ("table5", ROUTING)):
        with (output / (table + ".csv")).open("x", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(summaries[keys[0]]))
            writer.writeheader()
            writer.writerows(summaries[k] for k in keys)
