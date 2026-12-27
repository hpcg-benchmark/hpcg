#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
"""Convert an HPCG A.dat (1-based i j value triplets from WriteProblem) to CSR binary.

We generated A.dat from the HPCG 3.1 source with WriteProblem enabled for the
single-process 64x64x64 problem (nx=ny=nz=64). This script only converts; the
original HPCG code is BSD-3-Clause. See docs/HPCG_REAL_MATRIX.md.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import time

import numpy as np
import pandas as pd
import scipy.sparse as sp

from prepare_synthetic import write_csr_binary


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("a_dat")
    ap.add_argument("--out", required=True)
    ap.add_argument("--unqualified-name", default="hpcg_64cube_27pt")
    args = ap.parse_args()
    t0 = time.time()
    df = pd.read_csv(args.a_dat, sep=r"\s+", header=None, names=["i", "j", "v"],
                     dtype={"i": np.int32, "j": np.int32, "v": np.float64})
    rows = df["i"].to_numpy(copy=False) - 1
    cols = df["j"].to_numpy(copy=False) - 1
    vals = df["v"].to_numpy(copy=False)
    n = int(max(rows.max(), cols.max())) + 1
    A = sp.coo_matrix((vals, (rows, cols)), shape=(n, n)).tocsr()
    A.sum_duplicates()
    A.eliminate_zeros()
    A.sort_indices()
    out = pathlib.Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    write_csr_binary(out, A)
    lens = np.diff(A.indptr)
    h = hashlib.sha256(out.read_bytes()).hexdigest()
    rec = {
        "name": args.unqualified_name,
        "source": "HPCG 3.1 GenerateProblem/WriteProblem, nx=ny=nz=64, single process/OpenMP, A.dat triplet file",
        "nrows": int(A.shape[0]),
        "ncols": int(A.shape[1]),
        "nnz": int(A.nnz),
        "mean_nnz_per_row": float(lens.mean()),
        "max_nnz_per_row": int(lens.max()),
        "min_nnz_per_row": int(lens.min()),
        "file": str(out),
        "sha256": h,
        "a_dat_sha256": hashlib.sha256(pathlib.Path(args.a_dat).read_bytes()).hexdigest(),
        "a_dat_bytes": pathlib.Path(args.a_dat).stat().st_size,
        "a_dat_lines": int(len(df)),
        "seconds": round(time.time() - t0, 2),
    }
    (out.parent / "manifest_hpcg.json").write_text(json.dumps([rec], indent=2, ensure_ascii=False), encoding="utf-8")
    print(rec)


if __name__ == "__main__":
    main()
