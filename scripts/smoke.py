#!/usr/bin/env python3
"""Run integrity tests and a small QVANN query workload on temporary input."""

import argparse
import csv
import os
import math
import random
import struct
import subprocess
import tempfile
from pathlib import Path


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=root / "build")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    binary = build / "qvann"
    if not binary.is_file() or not (build / "test_tamper").is_file():
        parser.error("build QVANN with BUILD_TESTING=ON before running this check")

    environment = dict(os.environ)
    for name in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS", "MKL_NUM_THREADS"):
        environment[name] = "1"
    subprocess.run(
        ["ctest", "--test-dir", str(build), "--output-on-failure"],
        env=environment,
        check=True,
    )
    with tempfile.TemporaryDirectory(prefix="qvann-smoke-") as temporary:
        work = Path(temporary)
        data = work / "data"
        data.mkdir()
        rng = random.Random(20261023)
        dimension = 16
        for name, count in (("sift_base.fvecs", 2048), ("sift_query.fvecs", 120)):
            with (data / name).open("wb") as stream:
                for _ in range(count):
                    coordinates = [rng.gauss(0, 1) for _ in range(dimension)]
                    stream.write(struct.pack("<i" + "f" * dimension, dimension, *coordinates))
        output = work / "output"
        command = [
            str(binary), "--dataset", str(data), "--base", "2048",
            "--queries", "20", "--query-offset", "100", "--repeats", "3",
            "--M", "16", "--ef-construction", "100", "--budget", "32",
            "--cache", str(work / "cache"), "--output", str(output),
        ]
        subprocess.run(command, env=environment, check=True)
        with (output / "per_query.csv").open() as stream:
            rows = list(csv.DictReader(stream))
        if len(rows) != 60 or any(row["verified"] != "1" for row in rows):
            raise RuntimeError("honest-query verification failed")
        with (output / "summary.csv").open() as stream:
            summary = next(csv.DictReader(stream))
        refined = sum(int(r["sq6_count"]) - int(r["k"]) for r in rows)
        eligible = sum(int(r["visited"]) - int(r["k"]) for r in rows)
        if not math.isclose(float(summary["rho_pct"]), 100 * refined / eligible, rel_tol=1e-5):
            raise RuntimeError("invalid pooled refinement rate")
        print("Smoke check passed: 60 verified query executions; integrity tests passed.")
        for target in ("precision_audit", "quantization"):
            if not (build / target).is_file():
                continue
            folder = work / target
            trial = [str(build / target)] + command[1:]
            trial[trial.index("--output") + 1] = str(folder)
            trial[trial.index("--queries") + 1] = "2"
            trial[trial.index("--repeats") + 1] = "1"
            subprocess.run(trial, env=environment, check=True)
            if target == "precision_audit":
                with (folder / "audit.csv").open() as stream:
                    checks = list(csv.DictReader(stream))
                if len(checks) != 2 or any(c["candidates"] != rows[i]["visited"]
                                           for i, c in enumerate(checks)):
                    raise RuntimeError("integer audit and production candidates differ")
            else:
                from precision import summarize
                summarize(folder, 2, 100, 1, 32)
                with (folder / "precision.csv").open() as stream:
                    for sample in csv.DictReader(stream):
                        if sample["schedule"] != "SQ4-SQ6-raw":
                            continue
                        ref = rows[int(sample["query"]) - 100]
                        if (any(sample[a] != ref[b] for a, b in [
                            ("candidates", "visited"), ("refined", "sq6_count"),
                            ("raw", "raw_count"), ("vo_bytes", "vo_bytes")])
                                or int(sample["hits"]) / 10 != float(ref["recall_at_k"])):
                            raise RuntimeError("precision ablation differs from production")
            print(target + ": cross-check passed")
        for method in ("annproof", "vlah", "mr"):
            if not (build / method).is_file():
                continue
            destination = work / method
            command = ["python3", str(root / "scripts/baseline.py"), method,
                       "--dataset", str(data), "--preset", "sift", "--base", "2048",
                       "--queries", "2", "--repeats", "1", "--profile", "diagnostic",
                       "--build-dir", str(build), "--cache", str(work / (method + "-cache")),
                       "--output", str(destination)]
            if method == "annproof":
                command += ["--shard-size", "256"]
            elif method == "vlah":
                command += ["--bucket-size", "256"]
            subprocess.run(command, env=environment, check=True)
            with (destination / "measurements.csv").open() as stream:
                samples = list(csv.DictReader(stream))
            if len(samples) != 2 or any(row["verified"] != "1" for row in samples):
                raise RuntimeError(method + " verification failed")
            print(method + ": query, proof and verification passed")
            if method == "annproof":
                other = work / "hnsw"
                command[command.index("--output") + 1] = str(other)
                subprocess.run(command + ["--graph", "hnsw"], env=environment, check=True)
                for folder, base_only in ((destination, True), (other, False)):
                    roots = (folder / "raw/trusted_roots.txt").read_text().split()
                    if (int(roots[roots.index("maxlevel") + 1]) == 0) != base_only:
                        raise RuntimeError("wrong graph mode")


if __name__ == "__main__":
    main()
