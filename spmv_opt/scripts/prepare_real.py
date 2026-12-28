#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
"""Download selected real matrices from the SuiteSparse Matrix Collection and
convert them to the binary CSR format used by spmv_bench.

Usage:
  python prepare_real.py --out-dir data/real --raw-dir data/raw_suitesparse

The raw .tar.gz archives are kept in --raw-dir (not in git); a manifest with
URLs, collection names, counts and SHA-256 hashes is written next to the CSRs.
Data citation: T. A. Davis and Y. Hu, The University of Florida Sparse Matrix
Collection, ACM TOMS 38(1), 2011; https://sparse.tamu.edu (accessed 2026-12-27).
License: the matrices themselves are CC-BY 4.0 and the website software is MIT
according to https://sparse.tamu.edu/about (accessed 2026-12-27). We preserve
the original matrix names and metadata files in --raw-dir. Conversions only
change storage: Matrix Market -> scipy CSR, duplicate entries summed, explicit
zeros removed, sorted indices, then little-endian binary CSR.
No matrix is redistributed in this repository; only download/convert scripts
and metadata are committed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import tarfile
import time
import urllib.request

import numpy as np
import scipy.io as sio
import scipy.sparse as sp


def write_csr_binary(path: pathlib.Path, A: sp.csr_matrix) -> None:
    A = A.tocsr()
    A.sort_indices()
    with open(path, "wb") as f:
        f.write(b"SPMVCSR1")
        f.write(np.asarray(A.shape[0], dtype="<i4").tobytes())
        f.write(np.asarray(A.shape[1], dtype="<i4").tobytes())
        f.write(np.asarray(A.nnz, dtype="<i8").tobytes())
        f.write(A.indptr.astype("<i8", copy=False).tobytes())
        f.write(A.indices.astype("<i4", copy=False).tobytes())
        f.write(A.data.astype("<f8", copy=False).tobytes())


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


MATRICES = [
    ("HB", "bcsstk14", "structural engineering, symmetric, finite element"),
    ("HB", "bcsstk18", "structural engineering, symmetric, finite element"),
    ("SNAP", "email-Eu-core", "directed email network, power-law degrees"),
    ("SNAP", "wiki-Vote", "directed Wikipedia voting network, power-law degrees"),
    ("SNAP", "cit-HepPh", "citation network, high length skew"),
    ("DIMACS10", "coAuthorsDBLP", "co-authorship graph, sparse"),
    ("SNAP", "web-Google", "web graph, large scale, very skewed degrees"),
]


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default="data/real")
    ap.add_argument("--raw-dir", default="data/raw_suitesparse")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    outdir = pathlib.Path(args.out_dir)
    rawdir = pathlib.Path(args.raw_dir)
    outdir.mkdir(parents=True, exist_ok=True)
    rawdir.mkdir(parents=True, exist_ok=True)
    only = set(x for x in args.only.split(",") if x)
    manifest = []
    for group, name, note in MATRICES:
        if only and name not in only:
            continue
        url = f"https://sparse.tamu.edu/MM/{group}/{name}.tar.gz"
        tar_path = rawdir / f"{name}.tar.gz"
        if not tar_path.exists():
            print("downloading", url, flush=True)
            req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0 (SpMV course project)"})
            with urllib.request.urlopen(req, timeout=120) as resp, open(tar_path, "wb") as dst:
                while True:
                    buf = resp.read(1 << 20)
                    if not buf:
                        break
                    dst.write(buf)
        tar_sha = sha256_file(tar_path)
        t0 = time.time()
        with tarfile.open(tar_path, "r:gz") as tf:
            member = next(m for m in tf.getmembers() if m.name.endswith(".mtx"))
            with tf.extractfile(member) as fh:
                A = sio.mmread(fh)
        if sp.issparse(A):
            A = A.tocsr().astype(np.float64)
            A.sum_duplicates()
            A.eliminate_zeros()
            A.sort_indices()
        else:
            raise TypeError(f"{name}: mmread returned {type(A)}")
        read_s = time.time() - t0
        out = outdir / f"{name}.csr"
        t0 = time.time()
        write_csr_binary(out, A)
        write_s = time.time() - t0
        lens = np.diff(A.indptr)
        rec = {
            "name": name,
            "group": group,
            "collection": "SuiteSparse Matrix Collection",
            "url": url,
            "suite_sparse_page": f"https://sparse.tamu.edu/{group}/{name}",
            "description": note,
            "nrows": int(A.shape[0]),
            "ncols": int(A.shape[1]),
            "nnz": int(A.nnz),
            "mean_nnz_per_row": float(lens.mean()) if len(lens) else 0.0,
            "max_nnz_per_row": int(lens.max()) if len(lens) else 0,
            "min_nnz_per_row": int(lens.min()) if len(lens) else 0,
            "file": str(out),
            "sha256": sha256_file(out),
            "tar_sha256": tar_sha,
            "tar_bytes": tar_path.stat().st_size,
            "read_seconds": round(read_s, 2),
            "write_seconds": round(write_s, 2),
        }
        manifest.append(rec)
        print(f"{name}: n={A.shape[0]}x{A.shape[1]} nnz={A.nnz:,} avg={lens.mean():.2f} "
              f"max={lens.max()} read={read_s:.1f}s", flush=True)
        (outdir / "manifest_real.json").write_text(
            json.dumps(manifest, indent=2, ensure_ascii=False), encoding="utf-8")
    print("wrote", outdir / "manifest_real.json")


if __name__ == "__main__":
    main()
