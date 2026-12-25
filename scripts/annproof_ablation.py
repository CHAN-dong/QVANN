#!/usr/bin/env python3
"""Response R3-D5. Compare ANNProof NSW and HNSW on identical construction caches."""

import argparse
import csv
import json
from pathlib import Path
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def main():
    cfg = json.loads((ROOT / "configs/baselines.json").read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--cache", type=Path, default=ROOT / "cache")
    parser.add_argument("--datasets", choices=cfg["datasets"], nargs="+", default=list(cfg["datasets"]))
    parser.add_argument("--base", type=int, help="diagnostic prefix, with two queries per setting")
    args = parser.parse_args()
    if len(set(args.datasets)) != len(args.datasets):
        parser.error("duplicate dataset")
    diagnostic = args.base is not None
    profile = "diagnostic" if diagnostic else "paper"
    args.output.mkdir(parents=True, exist_ok=False)
    results = []
    for dataset in args.datasets:
        for ef in (10, 50, cfg["overrides"][dataset]["annproof"]["efSearch"]):
            window = None
            for graph in ("nsw", "hnsw"):
                output = args.output / dataset / f"{graph}-{ef}"
                command = [sys.executable, ROOT / "scripts/baseline.py", "annproof",
                           "--preset", dataset, "--dataset", args.data_root / dataset,
                           "--build-dir", args.build_dir, "--cache", args.cache / dataset,
                           "--output", output, "--profile", profile, "--graph", graph,
                           "--ef-search", str(ef)]
                if diagnostic:
                    command.extend(["--base", str(args.base), "--queries", "2", "--repeats", "1"])
                subprocess.run(command, check=True)
                with (output / "measurements.csv").open() as stream:
                    rows = list(csv.DictReader(stream))
                keys = [(r["query"], r["repeat"]) for r in rows]
                if window is not None and window != keys:
                    raise ValueError("query windows differ")
                window = keys
                def mean(key):
                    return statistics.fmean(float(row[key]) for row in rows)
                results.append([profile, dataset, ef, graph.upper(), 100 * mean("recall"),
                                mean("query_ms"), mean("vo_bytes") / 1000, mean("verify_ms")])
    with (args.output / "summary.csv").open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["profile", "dataset", "efSearch", "graph", "recall10_pct",
                         "query_ms", "vo_kb", "verify_ms"])
        writer.writerows(results)


if __name__ == "__main__":
    main()
