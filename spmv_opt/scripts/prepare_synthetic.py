#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
"""Generate deterministic synthetic CSR matrices for the SpMV experiments.

Usage:
  python prepare_synthetic.py --out-dir data/synthetic --n 250000 \
      --avg "4,8,16,32,64,128" --seed 20261227

Each matrix is random uniform (with replacement before CSR deduplication), so the
actual nnz per row is close to the requested mean. Files are written in the
small binary CSR format understood by spmv_bench.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import time

import numpy as np
import scipy.sparse as sp


def write_csr_binary(path: pathlib.Path, A: sp.csr_matrix) -> None:
    A = A.tocsr()
    A.sort_indices()
    indptr = A.indptr.astype("<i8", copy=False)
    indices = A.indices.astype("<i4", copy=False)
    data = A.data.astype("<f8", copy=False)
    with open(path, "wb") as f:
        f.write(b"SPMVCSR1")
        f.write(np.asarray(A.shape[0], dtype="<i4").tobytes())
        f.write(np.asarray(A.shape[1], dtype="<i4").tobytes())
        f.write(np.asarray(A.nnz, dtype="<i8").tobytes())
        f.write(indptr.tobytes())
        f.write(indices.tobytes())
        f.write(data.tobytes())


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default="data/synthetic")
    ap.add_argument("--n", type=int, default=250_000)
    ap.add_argument("--avg", default="4,8,16,32,64,128")
    ap.add_argument("--seed", type=int, default=20261227)
    args = ap.parse_args()
    outdir = pathlib.Path(args.out_dir)
    outdir.mkdir(parents=True, exist_ok=True)
    manifest = []
    manifest_path = outdir / "manifest_synthetic.json"
    if manifest_path.exists():
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (json.JSONDecodeError, OSError):
            manifest = []
    n = args.n
    for k, tok in enumerate(args.avg.split(",")):
        avg = float(tok)
        name = f"syn_n{n}_avg{str(tok).replace('.', 'p')}"
        path = outdir / f"{name}.csr"
        t0 = time.time()
        # Independent deterministic stream for each density.
        rng = np.random.default_rng(args.seed + 1000 * k)
        A = sp.random(
            n, n, density=avg / n, format="csr", dtype=np.float64,
            random_state=rng, data_rvs=lambda size: rng.uniform(0.5, 1.5, size),
        )
        A.sum_duplicates()
        A.sort_indices()
        gen_s = time.time() - t0
        t0 = time.time()
        write_csr_binary(path, A)
        io_s = time.time() - t0
        lens = np.diff(A.indptr)
        rec = {
            "name": name,
            "source": "synthetic: scipy.sparse.random uniform positions, U(0.5,1.5) values",
            "seed": args.seed + 1000 * k,
            "requested_mean_nnz_per_row": avg,
            "nrows": int(A.shape[0]),
            "ncols": int(A.shape[1]),
            "nnz": int(A.nnz),
            "mean_nnz_per_row": float(lens.mean()),
            "max_nnz_per_row": int(lens.max()),
            "min_nnz_per_row": int(lens.min()),
            "file": str(path),
            "sha256": sha256_file(path),
            "generation_seconds": round(gen_s, 3),
            "write_seconds": round(io_s, 3),
        }
        manifest = [r for r in manifest if r.get("name") != name] + [rec]
        print(f"{name}: n={A.shape[0]} nnz={A.nnz:,} avg={lens.mean():.3f} max={lens.max()} "
              f"gen={gen_s:.1f}s write={io_s:.1f}s", flush=True)
        (outdir / "manifest_synthetic.json").write_text(
            json.dumps(manifest, indent=2, ensure_ascii=False), encoding="utf-8")
    print("wrote", outdir / "manifest_synthetic.json")


if __name__ == "__main__":
    main()
