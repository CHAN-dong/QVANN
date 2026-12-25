#!/usr/bin/env python3
"""Figure 10. Linux example after a Release build:

python3 scripts/maintenance.py --preset sift --dataset data/sift --output results/update-sift

Use a fresh output directory. Supply --v3db-model DIR for the rebuild baseline
(model.json, centers.npy and books.npy from IVF-PQ training, Rust nightly required).
The default run covers QVANN, ANNProof insertion and MR-tree. Unsupported
operations have no timing rows. With --v3db-model all four methods run.
Inputs use identical IDs and in-range blends for all methods. Query rows
100--199 are used only for exhaustive ground truth and post-update checks.
Times exclude loading, initial construction, audit and recall measurement.
total_ms is a batch time. us_vector = 1000 * total_ms / updated_vector_count.
"""

import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import tempfile

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
METHODS = ["QVANN", "ANNProof", "MR-tree", "V3DB"]


def read_rows(path, n):
    d = int(np.fromfile(path, "<i4", count=1)[0])
    if d <= 0 or d % 4:
        raise ValueError("Expected fvecs with dimension divisible by four")
    rows = np.memmap(path, "<f4", "r", shape=(n, d + 1))
    if not (rows[:, 0].view("<i4") == d).all():
        raise ValueError(f"Inconsistent dimensions in {path}")
    data = rows[:, 1:].copy()
    for i in range(0, n, 8192):
        if not np.isfinite(data[i : i + 8192]).all():
            raise ValueError(f"Nonfinite coordinates in {path}")
    return data


def size(n, t):
    return (n * t + 500) // 1000


def top(a, ids):
    # Deterministic ties by immutable ID
    out = []
    for row in a:
        thresh = np.partition(row, 9)[9]
        keep = np.flatnonzero(row <= thresh)
        ix = keep[np.lexsort((ids[keep], row[keep]))[:10]]
        out.append(ids[ix])
    return np.array(out, np.int32)


def dist(q, x):
    y = x.astype("d")
    return (q * q).sum(1)[:, None] + np.einsum("ij,ij->i", y, y)[None, :] - 2 * (q @ y.T)


def prepare(ds, data, n, p, seed):
    x = read_rows(data / "sift_base.fvecs", n)
    d = x.shape[1]
    q = read_rows(data / "sift_query.fvecs", 200)[100:]
    if q.shape[1] != d:
        raise ValueError("Query dimension differs from base")
    x.tofile(p / "base")
    q.tofile(p / "queries")
    lo = x.min(0)
    hi = x.max(0)
    rng = np.random.default_rng(seed)
    b = size(n, 10)
    ids = rng.permutation(n)[:b].astype(np.int32)
    ids.tofile(p / "ids")

    def blend(u, v, z):
        y = (1 - z) * u + z * v
        if ds == "sift":
            y = np.rint(y)
        if ds in ["nytimes", "glove"]:
            y /= np.linalg.norm(y, axis=1)[:, None]
        return y.astype("f")

    def samples(mod):
        y = np.empty((b, d), "f")
        pending = np.arange(b)
        for _ in range(512):
            if not len(pending):
                break
            u = x[ids[pending]] if mod else x[rng.integers(0, n, len(pending))]
            v = x[rng.integers(0, n, len(pending))]
            z = np.where((pending % 2 == 0) & mod, 0.005, 0.25).astype("f")[:, None]
            a = blend(u, v, z)
            ok = ((a >= lo) & (a <= hi)).all(1) & (a != u).any(1)
            y[pending[ok]] = a[ok]
            pending = pending[~ok]
        if len(pending):
            raise ValueError("Cannot generate in-range, non-identical updates")
        return y

    ins = samples(False)
    mod = samples(True)
    ins.tofile(p / "insert")
    mod.tofile(p / "modify")
    q = q.astype("d")
    dm = np.empty((100, n), "d")
    for i in range(0, n, 8192):
        dm[:, i : i + 8192] = dist(q, x[i : i + 8192])
    di = dist(q, ins)
    dr = dist(q, mod)
    allid = np.arange(n, dtype=np.int32)
    for t in [1]:
        k = size(n, t)
        top(np.hstack([dm, di[:, :k]]), np.arange(n + k)).tofile(p / f"insert{t}")
        dd = dm.copy()
        dd[:, ids[:k]] = np.inf
        top(dd, allid).tofile(p / f"delete{t}")
        dd[:, ids[:k]] = dr[:, :k]
        top(dd, allid).tofile(p / f"modify{t}")

    return d, hashlib.sha256(x).hexdigest()


def summarize(directory, ds, methods, n):
    summary = []
    for method in methods:
        with (directory / f"{method}_{ds}.csv").open() as stream:
            rows = list(csv.DictReader(stream))
        ops = ["insert"] if method == "ANNProof" else ["insert", "delete", "modify"]
        if len(rows) != 5 * len(ops):
            raise ValueError("Incomplete runs for " + method)
        for op in ops:
            batch = [row for row in rows if row["operation"] == op]
            if [int(row["repeat"]) for row in batch] != list(range(1, 6)) or any(
                row["checked"] != "1" or int(row["count"]) != size(n, 1) or row["per_mille"] != "1"
                for row in batch
            ):
                raise ValueError(f"Invalid measurements for {method} {op}")
            if len({(row["digest"], row["recall10_pct"]) for row in batch}) != 1:
                raise ValueError(f"Inconsistent snapshots for {method} {op}")
            for row in batch:
                total = float(row["total_ms"])
                if (
                    row["method"] != method
                    or row["dataset"] != ds
                    or row["mode"] != ("Rebuild" if method == "V3DB" else "Incremental")
                    or not math.isclose(float(row["index_ms"]) + float(row["ads_ms"]), total)
                    or not math.isclose(total * 1000 / int(row["count"]), float(row["us_vector"]))
                    or not 0 <= float(row["recall10_pct"]) <= 100
                ):
                    raise ValueError(f"Invalid time, mode or recall for {method} {op}")
            record = {
                k: batch[0][k]
                for k in ("dataset", "method", "mode", "operation", "per_mille", "count")
            }
            for key in ("index_ms", "ads_ms", "total_ms", "us_vector", "recall10_pct"):
                numbers = [float(row[key]) for row in batch]
                if not all(math.isfinite(v) and v >= 0 for v in numbers):
                    raise ValueError(f"Invalid {key} for {method} {op}")
                record[key + "_mean"] = statistics.mean(numbers)
                record[key + "_sd"] = statistics.stdev(numbers)
            summary.append(record)
    with (directory / "summary.csv").open("x", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(summary[0]))
        writer.writeheader()
        writer.writerows(summary)


def main():
    paper = json.loads((ROOT / "configs/paper.json").read_text())
    baseline = json.loads((ROOT / "configs/baselines.json").read_text())
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--preset", choices=paper["table2"], required=True)
    parser.add_argument("--dataset", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cache", type=Path, default=ROOT / "cache")
    parser.add_argument("--base", type=int, help="diagnostic prefix, at least 1000 vectors")
    parser.add_argument("--methods", choices=METHODS, nargs="+")
    parser.add_argument("--v3db-model", type=Path)
    args = parser.parse_args()
    methods = args.methods or (METHODS if args.v3db_model else METHODS[:3])
    if "V3DB" in methods and not args.v3db_model:
        parser.error("V3DB requires --v3db-model")
    if len(set(methods)) != len(methods):
        parser.error("duplicate method")
    ds = args.preset
    cfg = paper["table2"][ds]
    ef = baseline["overrides"][ds]["annproof"]["efSearch"]
    n = cfg["N"] if args.base is None else args.base
    if n < 1000 or n > cfg["N"]:
        parser.error("invalid prefix")
    plan = paper["figure10"]
    if [plan[k] for k in ("per_mille", "repeats", "queries", "query_offset", "k")] != [
        1,
        5,
        100,
        100,
        10,
    ]:
        parser.error("maintenance drivers require the Figure 10 protocol")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    build = args.build_dir.resolve()
    with tempfile.TemporaryDirectory(dir=output) as work:
        p = Path(work) / ds
        p.mkdir()
        if args.base is None and cfg.get("query_file_sha256"):
            with (args.dataset / "sift_query.fvecs").open("rb") as query_file:
                if hashlib.sha256(query_file.read()).hexdigest() != cfg["query_file_sha256"]:
                    raise ValueError("query file differs from paper preset")
        d, digest = prepare(ds, args.dataset, n, p, plan["seed"])
        if args.base is None and cfg.get("base_payload_sha256", digest) != digest:
            raise ValueError("base payload differs from paper preset")
        graph = (
            args.cache.resolve()
            / ds
            / f"{digest[:16]}_M{cfg['M']}_efc{cfg['efConstruction']}.index"
        )
        settings = dict(
            plan,
            dataset=ds,
            methods=methods,
            N=n,
            dimension=d,
            base_sha256=digest,
            profile="diagnostic" if args.base else "paper",
            E=cfg["E"],
            efSearch=ef,
            M=cfg["M"],
            efConstruction=cfg["efConstruction"],
        )
        (output / "settings.json").write_text(json.dumps(settings, indent=2))
        env = dict(
            os.environ, IM_WORK=work, OUT=str(output), OMP_NUM_THREADS=str(cfg["build_threads"])
        )
        for method in methods:
            if method == "V3DB":
                from maintenance_v3db import rebuild

                rebuild(ds, p, n, d, args.v3db_model, build, output)
                continue
            binary = "maintenance_mr" if method == "MR-tree" else "maintenance_graph"
            cmd = [
                build / binary,
                ds,
                str(n),
                str(d),
                str(cfg["E"]),
                str(ef),
                str(cfg["M"]),
                str(cfg["efConstruction"]),
            ]
            if method != "MR-tree":
                cmd.extend([graph, method])
            subprocess.run(cmd, env=env, check=True)
    summarize(output, ds, methods, n)


if __name__ == "__main__":
    main()
