"""V3DB snapshot reconstruction from trained IVF centers and residual PQ codebooks."""

import csv
import ctypes as ct
import json
from pathlib import Path
import subprocess
import time

import numpy as np

from maintenance import ROOT, size, top


def ptr(x):
    if not x.flags.c_contiguous:
        raise ValueError("non-contiguous input")
    return ct.c_void_p(x.ctypes.data)


def bindings(build):
    # Compile outside the timed region. Plonky2 requires nightly Rust.
    target = build / "maintenance-rust"
    subprocess.run(
        [
            "cargo",
            "+nightly-2026-10-16",
            "build",
            "--release",
            "--locked",
            "--manifest-path",
            ROOT / "src/maintenance/v3db/Cargo.toml",
            "--target-dir",
            target,
        ],
        check=True,
    )
    lib = ct.CDLL(str(target / "release/libmaintenance_commit.so"))
    commit = lib.lists
    snapshot = lib.snapshot
    encode = ct.CDLL(str(build / "libmaintenance_pq.so")).encode
    commit.argtypes = [ct.c_size_t] * 4 + [ct.c_void_p] * 3
    snapshot.argtypes = [ct.c_size_t] * 3 + [ct.c_void_p] * 4
    encode.argtypes = [ct.c_int] * 4 + [ct.c_void_p] * 5
    commit.restype = snapshot.restype = encode.restype = None
    return commit, snapshot, encode


clock = time.perf_counter


def nearest(x, c):
    mat = c.astype("d")
    norm = np.einsum("ij,ij->i", mat, mat)
    out = np.empty(len(x), "i")
    for i in range(0, len(x), 4096):
        out[i : i + 4096] = np.argmin(norm - 2.0 * (x[i : i + 4096].astype("d") @ mat.T), axis=1)
    return out


def rebalance(x, c, labels, cap):
    sz = np.bincount(labels, minlength=len(c))
    moves = 0
    while sz.max() > cap:
        free = np.flatnonzero(sz < cap)
        ids = np.flatnonzero(sz[labels] > cap)
        dest = free[nearest(x[ids], c[free])]
        cost = lambda ix: np.sum((x[ids].astype("i") - c[ix]).astype("int64") ** 2, axis=1)
        priority = np.argsort(cost(dest) - cost(labels[ids]), kind="stable")
        old = moves
        for k in priority:
            i = ids[k]
            a = labels[i]
            b = dest[k]
            if sz[a] > cap and sz[b] < cap:
                sz[a] -= 1
                sz[b] += 1
                labels[i] = b
                moves += 1
        assert moves > old
    return sz, moves


def rebuild(ds, p, n, d, md, build_dir, output):
    if not __debug__:
        raise RuntimeError("Python assertions are required for the integrity checks")
    expected = json.loads((ROOT / "configs/baselines.json").read_text())["v3db"]["maintenance"][ds]
    meta = json.loads((md / "model.json").read_text())
    C = np.ascontiguousarray(np.load(md / "centers.npy"), dtype="i")
    B = np.ascontiguousarray(np.rint(np.load(md / "books.npy")), dtype="i")
    M, K, w = B.shape
    L = len(C)
    probe = expected["nprobe"]
    cap = expected["capacity"]
    # A diagnostic prefix may use a smaller padded domain. Never change the
    # full-scale paper capacity based on a prefix-trained model.
    paper = json.loads((ROOT / "configs/paper.json").read_text())["table2"][ds]
    if n < paper["N"]:
        cap = 1 << ((n + size(n, 1) - 1) // L).bit_length()
    if (
        C.shape != (L, d)
        or M * w != d
        or not 1 <= w <= 3
        or (L, M, K) != (expected["nlist"], expected["M"], expected["K"])
        or L & (L - 1)
        or cap & (cap - 1)
        or cap * L < n + size(n, 1)
        or K > 65536
        or meta["vmax"] <= meta["vmin"]
        or C.min() < 0
        or C.max() > 65535
        or np.abs(B.astype("int64")).max() > 65535
    ):
        raise ValueError("Incompatible IVF-PQ model or capacity")
    commit, snapshot, encode = bindings(build_dir)
    scale = lambda y: np.clip(
        np.rint((y.astype("d") - meta["vmin"]) * (65535 / (meta["vmax"] - meta["vmin"]))), 0, 65535
    ).astype("uint16")
    Q = scale(np.fromfile(p / "queries", "f").reshape(-1, d)).astype("int64")
    base = np.fromfile(p / "base", "f").reshape(n, d)
    targets = np.fromfile(p / "ids", "i")
    print(ds, n, M, K, cap, probe, flush=True)

    def build(ids, patch, updated):
        X = np.empty((len(ids), d), "uint16")
        for st in range(0, len(ids), 4096):
            ii = ids[st : st + 4096]
            X[st : st + len(ii)] = scale(base[np.minimum(ii, n - 1)])
        if patch is not None:
            X[patch] = scale(updated)
        labels = nearest(X, C)
        sz, moves = rebalance(X, C, labels, cap)
        codes = np.empty((len(ids), M), "uint16")
        encode(len(ids), d, M, K, ptr(X), ptr(C), ptr(labels), ptr(B), ptr(codes))
        order = labels.argsort(kind="stable")
        pos = np.arange(len(ids)) + np.repeat(np.arange(L) * cap - (sz.cumsum() - sz), sz)
        items = np.full(L * cap, -1, "i")
        items[pos] = ids[order]
        pq = np.zeros((L * cap, M), "uint16")
        pq[pos] = codes[order]
        return items.reshape(L, cap), pq.reshape(L, cap, M), moves

    def ads(items, pq):
        roots = np.empty(L, "uint64")
        commit(0, L, cap, M, ptr(items), ptr(pq), ptr(roots))
        result = np.empty(2, "uint64")
        snapshot(L, d, K, ptr(C), ptr(B), ptr(roots), ptr(result))
        h, cb = map(int, result)
        return (h, cb), roots

    def check(items, pq, ids, roots, truth, rep):
        mask = items >= 0
        assert np.array_equal(np.sort(items[mask]), ids) and pq.max() < K and not np.any(pq[~mask])
        i = (rep * 97) % L
        single = np.empty(1, "uint64")
        commit(i, 1, cap, M, ptr(items[i]), ptr(pq[i]), ptr(single))
        assert single[0] == roots[i]
        hits = 0
        for q, gt in zip(Q, truth):
            ix = np.argsort(np.sum((C - q) ** 2, axis=1), kind="stable")[:probe]
            idsq = []
            scores = []
            for j in ix:
                k = int(mask[j].sum())
                if not k:
                    continue
                lut = np.sum((B - (q - C[j]).reshape(M, 1, w)) ** 2, axis=2)
                scores.append(lut[np.arange(M), pq[j, :k]].sum(1))
                idsq.append(items[j, :k])
            if not scores:
                continue
            candidates = np.concatenate(idsq)
            got = (
                top(np.concatenate(scores)[None, :], candidates)[0]
                if len(candidates) >= 10
                else candidates
            )
            hits += len(set(got) & set(gt))
        return hits / 10

    out = output / ("V3DB_" + ds + ".csv")
    # Build once, outside update timers.
    before = build(np.arange(n, dtype="i"), None, None)
    old, _ = ads(*before[:2])
    del before
    print("initial", ds, old, flush=True)
    f = out.open("x")
    wr = csv.writer(f)
    wr.writerow(
        "dataset,method,mode,operation,per_mille,count,repeat,index_ms,ads_ms,total_ms,us_vector,recall10_pct,checked,digest,detail".split(
            ","
        )
    )
    for t in [1]:
        m = size(n, t)
        for op in ["insert", "delete", "modify"]:
            patch = updated = None
            if op != "delete":
                updated = np.fromfile(p / op, "f", count=m * d).reshape(m, d)
                patch = np.arange(n, n + m) if op == "insert" else targets[:m]
            truth = np.fromfile(p / (op + str(t)), "i").reshape(-1, 10)
            previous = None
            for rep in range(1, 6):
                start = clock()
                ids = np.arange(n + (m if op == "insert" else 0), dtype="i")
                if op == "delete":
                    ids = np.delete(ids, targets[:m])
                items, pq, moves = build(ids, patch, updated)
                mid = clock()
                digest, roots = ads(items, pq)
                stop = clock()
                assert digest[0] != old[0] and digest[1] == old[1]
                recall = check(items, pq, ids, roots, truth, rep)
                assert previous is None or previous == (digest, recall)
                previous = digest, recall
                wr.writerow(
                    [
                        ds,
                        "V3DB",
                        "Rebuild",
                        op,
                        t,
                        m,
                        rep,
                        1000 * (mid - start),
                        1000 * (stop - mid),
                        1000 * (stop - start),
                        1e6 * (stop - start) / m,
                        recall,
                        1,
                        str(digest[0]) + "-" + str(digest[1]),
                        "moved=" + str(moves),
                    ]
                )
                f.flush()
                print(ds, t, op, rep, mid - start, stop - mid, recall, flush=True)
                del items, pq
    f.close()
