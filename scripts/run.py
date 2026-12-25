#!/usr/bin/env python3
"""Run QVANN with a dataset preset or explicit graph and query parameters."""

import argparse
import os
import json
import subprocess
import time
from pathlib import Path

PAPER = json.loads((Path(__file__).resolve().parents[1] / "configs/paper.json").read_text())
PRESETS = {
    name: tuple(cfg[k] for k in ("N", "M", "efConstruction", "E"))
    for name, cfg in PAPER["table2"].items()
}


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dataset", type=Path, required=True)
    parser.add_argument("--preset", choices=PRESETS)
    parser.add_argument("--base", type=int)
    parser.add_argument("--M", type=int)
    parser.add_argument("--ef-construction", type=int)
    parser.add_argument("--budget", type=int)
    parser.add_argument("--k", default="10", help="result size or comma-separated sizes (Fig. 8)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--precision", action="store_true", help="measure Tables 4 and 5 at fixed E")
    mode.add_argument("--audit", action="store_true",
                        help="R2-W1 integer reference checks, once per query, k=10")
    parser.add_argument("--queries", type=int)
    parser.add_argument("--query-offset", type=int, default=100)
    parser.add_argument("--repeats", type=int)
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--build-dir", type=Path, default=root / "build")
    args = parser.parse_args()
    if args.queries is None:
        args.queries = 100
    if args.cache is None:
        args.cache = root / "cache" / (args.preset or "")
    defaults = PRESETS.get(args.preset, (100000, 16, 100, 64))
    values = (args.base, args.M, args.ef_construction, args.budget)
    base, degree, construction, budget = [
        default if value is None else value for value, default in zip(values, defaults)
    ]
    if args.audit and (args.k != "10" or args.repeats not in (None, 1)):
        parser.error("--audit uses k=10 and one independent pass; omit --repeats")
    if args.repeats is None:
        args.repeats = 1 if args.audit else 3
    if args.precision and args.k != "10":
        parser.error("--precision requires k=10")
    target = "precision_audit" if args.audit else "quantization" if args.precision else "qvann"
    binary = args.build_dir.resolve() / target
    if not binary.is_file():
        parser.error("build QVANN with CMake first")
    for name in ("sift_base.fvecs", "sift_query.fvecs"):
        if not (args.dataset / name).is_file():
            parser.error("missing input: " + str(args.dataset / name))
    output = (args.output or root / "results" / time.strftime("%Y%m%d-%H%M%S")).resolve()
    if output.exists() and any(output.iterdir()):
        parser.error("choose a new or empty output directory")
    environment = dict(os.environ)
    environment.pop("QVANN_INDEX_PATH", None)
    for name in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS", "MKL_NUM_THREADS"):
        environment[name] = "1"
    command = [
        str(binary), "--dataset", str(args.dataset.resolve()), "--base", str(base),
        "--M", str(degree), "--ef-construction", str(construction), "--budget", str(budget),
        "--k", str(args.k), "--queries", str(args.queries),
        "--query-offset", str(args.query_offset), "--repeats", str(args.repeats),
        "--build-threads", str(PAPER["table2"].get(args.preset, {}).get("build_threads", 1)),
        "--cache", str(args.cache.resolve()), "--output", str(output),
    ]
    from reproduce import sha
    output.mkdir(parents=True, exist_ok=True)
    manifest = output / "run.json"
    record = dict(status="running", target=target, preset=args.preset, N=base, M=degree,
                  efConstruction=construction, E=budget, k=[int(k) for k in args.k.split(",")],
                  queries=args.queries, query_offset=args.query_offset, repeats=args.repeats,
                  binary_sha256=sha(binary), query_sha256=sha(args.dataset / "sift_query.fvecs"))
    manifest.write_text(json.dumps(record, indent=2) + "\n")
    subprocess.run(command, env=environment, check=True)
    if args.precision:
        from precision import summarize
        summarize(output, args.queries, args.query_offset, args.repeats, budget)
    identity = json.loads((output / "input.json").read_text())
    graph = args.cache / (identity["base_sha256"][:16] + f"_M{degree}_efc{construction}.index")
    record.update(identity, graph_sha256=sha(graph), status="passed")
    manifest.write_text(json.dumps(record, indent=2) + "\n")
    print("Results:", output)


if __name__ == "__main__":
    main()
