#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
#
# Reproduce the three-round CPU and GPU suites used in the report.
# Run from anywhere. Data is expected at <repo-root>/data (see README).
#
#   bash spmv_opt/scripts/run_suite.sh cpu 40 3
#   sudo nvidia-smi -lgc 1590,1590     # optional but recommended for T4
#   bash spmv_opt/scripts/run_suite.sh gpu 3
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
DATA="${DATA_DIR:-$REPO/data}"
mode="${1:-}"
case "$mode" in
  cpu)
    threads="${2:-40}"; rounds="${3:-3}"
    cmake -S "$REPO/spmv_opt" -B "$REPO/build_spmv" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$REPO/build_spmv" -j
    export OMP_PROC_BIND="${OMP_PROC_BIND:-close}"
    export OMP_PLACES="${OMP_PLACES:-cores}"
    export OMP_WAIT_POLICY="${OMP_WAIT_POLICY:-active}"
    for r in $(seq 1 "$rounds"); do
      outdir="$REPO/results/cpu_r$r"; mkdir -p "$outdir"
      for f in "$DATA"/synthetic/*.csr "$DATA"/real/*.csr; do
        [ -e "$f" ] || continue
        name="$(basename "$f" .csr)"
        "$REPO/build_spmv/spmv_bench" "$f" --out "$outdir/$name.csv" \
          --reps 10 --warmup 3 --threads "$threads" > "$outdir/$name.log" 2>&1
        echo "cpu round $r: $name"
      done
    done
    ;;
  gpu)
    rounds="${2:-3}"
    cmake -S "$REPO/spmv_opt" -B "$REPO/build_gpu" -DCMAKE_BUILD_TYPE=Release \
      -DSPMV_OPT_ENABLE_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=75 \
      -DCMAKE_CUDA_COMPILER="${CMAKE_CUDA_COMPILER:-/usr/local/cuda/bin/nvcc}"
    cmake --build "$REPO/build_gpu" -j
    for r in $(seq 1 "$rounds"); do
      outdir="$REPO/results/gpu_r$r"; mkdir -p "$outdir"
      for f in "$DATA"/synthetic/*.csr "$DATA"/real/*.csr; do
        [ -e "$f" ] || continue
        name="$(basename "$f" .csr)"
        "$REPO/build_gpu/spmv_bench_gpu" "$f" --out "$outdir/$name.csv" \
          --reps 10 --warmup 3 > "$outdir/$name.log" 2>&1
        echo "gpu round $r: $name"
      done
    done
    ;;
  *)
    echo "usage: $0 {cpu [threads] [rounds] | gpu [rounds]}" >&2
    exit 2
    ;;
esac
