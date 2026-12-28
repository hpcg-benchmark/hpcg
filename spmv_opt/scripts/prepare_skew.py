#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
"""Generate fixed-n, fixed-nnz synthetic matrices with controlled row-length skew.

All matrices have n=250,000 rows, exactly 16,000,000 non-zeros, mean 64
nnz/row and U(0.5,1.5) values.  Row lengths are lognormal with unit mean and
sigma in {0,0.5,1.0,1.5}; larger sigma gives heavier tail while preserving
total nnz.  The purpose is to separate row-length skew from total data size:
the ordinary synthetic sweep changes both simultaneously.

Usage:
  python prepare_skew.py --out-dir data/skew --n 250000 --nnz 16000000 \
      --sigmas 0,0.5,1.0,1.5 --seed 20261228
"""
from __future__ import annotations

import argparse
import json
import pathlib
import time

import numpy as np
import scipy.sparse as sp

from prepare_synthetic import sha256_file, write_csr_binary


def make_lengths(rng: np.random.Generator, n: int, total: int, sigma: float) -> np.ndarray:
    if sigma <= 0:
        weights = np.ones(n, dtype=np.float64)
    else:
        weights = np.exp(sigma * rng.standard_normal(n) - 0.5 * sigma * sigma)
    raw = weights / weights.sum() * total
    lengths = np.floor(raw).astype(np.int64)
    remaining = int(total - lengths.sum())
    # Deterministic largest-remainder allocation to make the total exact.
    order = np.argsort(-(raw - lengths), kind="stable")
    lengths[order[:remaining]] += 1
    assert int(lengths.sum()) == total
    return lengths


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default="data/skew")
    ap.add_argument("--n", type=int, default=250_000)
    ap.add_argument("--nnz", type=int, default=16_000_000)
    ap.add_argument("--sigmas", default="0,0.5,1.0,1.5")
    ap.add_argument("--seed", type=int, default=20261228)
    args = ap.parse_args()
    outdir = pathlib.Path(args.out_dir)
    outdir.mkdir(parents=True, exist_ok=True)
    manifest = []
    n = args.n
    for k, token in enumerate(args.sigmas.split(",")):
        sigma = float(token)
        name = f"skew_lognormal_sig{token.replace('.', 'p')}"
        path = outdir / f"{name}.csr"
        t0 = time.time()
        rng = np.random.default_rng(args.seed + 1000 * k)
        lengths = make_lengths(rng, n, args.nnz, sigma)
        indptr = np.empty(n + 1, dtype=np.int64)
        indptr[0] = 0
        np.cumsum(lengths, out=indptr[1:])
        indices = np.empty(args.nnz, dtype=np.int32)
        values = np.empty(args.nnz, dtype=np.float64)
        for i in range(n):
            ln = int(lengths[i])
            if ln == 0:
                continue
            b = int(indptr[i]); e = b + ln
            indices[b:e] = rng.choice(n, size=ln, replace=False)
            values[b:e] = rng.uniform(0.5, 1.5, ln)
        A = sp.csr_matrix((values, indices, indptr), shape=(n, n))
        A.sort_indices()
        gen_s = time.time() - t0
        t0 = time.time()
        write_csr_binary(path, A)
        io_s = time.time() - t0
        lens = np.diff(A.indptr)
        rec = {
            "name": name,
            "source": "synthetic: fixed n/total nnz; lognormal row lengths (unit mean), uniform random columns within each row, U(0.5,1.5) values",
            "seed": args.seed + 1000 * k,
            "sigma_lognormal": sigma,
            "requested_nnz": args.nnz,
            "nrows": int(n), "ncols": int(n), "nnz": int(A.nnz),
            "mean_nnz_per_row": float(lens.mean()),
            "max_nnz_per_row": int(lens.max()),
            "min_nnz_per_row": int(lens.min()),
            "p99_nnz_per_row": float(np.percentile(lens, 99)),
            "p999_nnz_per_row": float(np.percentile(lens, 99.9)),
            "file": str(path), "sha256": sha256_file(path),
            "generation_seconds": round(gen_s, 2), "write_seconds": round(io_s, 2),
        }
        manifest.append(rec)
        print(f"{name}: sigma={sigma} nnz={A.nnz:,} mean={lens.mean():.2f} max={lens.max():,} "
              f"p99={np.percentile(lens,99):.0f} gen={gen_s:.1f}s", flush=True)
        (outdir / "manifest_skew.json").write_text(
            json.dumps(manifest, indent=2, ensure_ascii=False), encoding="utf-8")
    print("wrote", outdir / "manifest_skew.json")


if __name__ == "__main__":
    main()
