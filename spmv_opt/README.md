# spmv_opt — SpMV / CSR optimization and Roofline benchmark

This directory is an **additive research/teaching module** for the HPCG repository.
It does not modify HPCG's reference kernels or default benchmark path. It is the
companion code for the course project *SpMV / CSR: vectorization, multithreading
and bandwidth/Roofline analysis of an HPCG core kernel*.

Author: Changjun Xie (谢长君), GitHub **[@Drizel-zhui](https://github.com/Drizel-zhui)**.

## What is here

| Path | Purpose |
|---|---|
| `include/spmv_opt/spmv.hpp`, `src/spmv.cpp` | Portable CSR type, scalar / OpenMP / AVX-512 / SELL-C kernels |
| `bench/spmv_bench.cpp` | CPU benchmark, correctness check and CSV writer |
| `bench/bench_mkl.cpp` | optional Intel oneMKL 2026.3 `mkl_sparse_d_mv` CPU external baseline |
| `cuda/bench_gpu.cu` | CUDA kernels: thread-per-row, warp-per-row, sub-warp G=4/8/16 |
| `cuda/bench_cusparse.cu` | optional NVIDIA cuSPARSE default CSR SpMV external baseline |
| `bench/stream_cpu.cpp`, `cuda/stream_gpu.cu` | STREAM-like Triad bandwidth roof measurements |
| `tests/test_spmv.cpp` | tiny hand-checked case + 257×193 random matrix check |
| `scripts/prepare_synthetic.py` | deterministic 250,000-row sparsity sweep |
| `scripts/prepare_skew.py` | fixed-n / fixed-nnz lognormal row-length skew sweep |
| `scripts/prepare_real.py` | download/convert the seven SuiteSparse matrices |
| `scripts/convert_hpcg_dat.py` | convert an HPCG `A.dat` (1-based triplets) to CSR binary |
| `scripts/run_suite.sh` | recurrence wrapper for the three-round CPU/GPU suite |

The full report, raw CSV results, manifests, figures and licenses are in the
materials repository:
<https://github.com/Drizel-zhui/hpcg-spmv-csr-project>.

## Requirements

- C++17 compiler, CMake >= 3.18, OpenMP (GCC 11.4 / Ubuntu 22.04 was used).
- AVX-512F host for the `*avx512*` kernels; all other CPU kernels remain usable
  on a non-AVX-512 host. The code compiles the AVX-512 paths only when
  `__AVX512F__` is defined.
- Python 3.10+, numpy, scipy (and pandas only for the analysis scripts).
- Optional GPU path: CUDA 12.8 with an NVIDIA T4 (`sm_75`) or another GPU.
  The CUDA benchmarks were built with `-DSPMV_OPT_ENABLE_CUDA=ON` and
  `-DCMAKE_CUDA_ARCHITECTURES=75`.

## Build and test (CPU)

From the repository root (the directory that contains `spmv_opt/`):

```bash
cmake -S spmv_opt -B build_spmv -DCMAKE_BUILD_TYPE=Release
cmake --build build_spmv -j
./build_spmv/test_spmv
# ALL TESTS PASSED (AVX-512) on the measured Xeon 8163 host
# or: ctest --test-dir build_spmv --output-on-failure
```

Build the CUDA benchmark too:

```bash
cmake -S spmv_opt -B build_gpu -DCMAKE_BUILD_TYPE=Release \
  -DSPMV_OPT_ENABLE_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=75 \
  -DCMAKE_CUDA_COMPILER=/usr/local/cuda/bin/nvcc
cmake --build build_gpu -j
```

## Data

The data files are generated/downloaded and are deliberately **not** committed.
From the repository root:

```bash
python -m venv venv && . venv/bin/activate
pip install numpy scipy pandas

# 1) 6 synthetic matrices, n=250000, means 4...128, seed 20261227
python spmv_opt/scripts/prepare_synthetic.py \
  --out-dir data/synthetic --n 250000 --avg 4,8,16,32,64,128 --seed 20261227

# 1b) 4 fixed-n / fixed-nnz lognormal row-length-skew matrices
python spmv_opt/scripts/prepare_skew.py \
  --out-dir data/skew --n 250000 --nnz 16000000 --sigmas 0,0.5,1.0,1.5 --seed 20261228

# 2) 7 real matrices from SuiteSparse (CC-BY-4.0)
python spmv_opt/scripts/prepare_real.py \
  --out-dir data/real --raw-dir data/raw_suitesparse

# 3) HPCG 64^3 matrix: generate A.dat with HPCG WriteProblem (single process)
#    and convert it with spmv_opt/scripts/convert_hpcg_dat.py
python spmv_opt/scripts/convert_hpcg_dat.py /path/to/A.dat \
  --out data/real/hpcg_64cube_27pt.csr
```

HPCG `A.dat` generation instructions, checksums, per-matrix provenance and
license notes are in `materials/docs/data_sources.md` in the materials repository.

## Run the experiments

CPU (the 40-thread Xeon setup):

```bash
export OMP_PROC_BIND=close OMP_PLACES=cores OMP_WAIT_POLICY=active
./build_spmv/spmv_bench data/synthetic/syn_n250000_avg64.csr \
  --out results/example.csv --reps 10 --warmup 3 --threads 40
```

GPU (the T4 setup; lock SM clock first for stable comparisons):

```bash
sudo nvidia-smi -lgc 1590,1590
./build_gpu/spmv_bench_gpu data/synthetic/syn_n250000_avg64.csr \
  --out results/example_gpu.csv --reps 10 --warmup 3

# cuSPARSE external baseline (same CSR / x / timing; converts col_idx to int64)
./build_gpu/spmv_bench_cusparse data/synthetic/syn_n250000_avg64.csr \
  --out results/example_cusparse.csv --reps 10 --warmup 3
```

Optional CPU vendor baseline (oneMKL 2026.3 via pip wheels; paths are
environment-specific):

```bash
python -m pip install mkl mkl-include mkl-devel
g++ -O3 -march=native -fopenmp -std=c++17 -I spmv_opt/include -I venv/include \
  spmv_opt/bench/bench_mkl.cpp build_spmv/libspmv_opt.a \
  venv/lib/libmkl_rt.so.3 -Wl,-rpath,$PWD/venv/lib -o build_spmv/spmv_bench_mkl
OMP_NUM_THREADS=40 MKL_NUM_THREADS=40 ./build_spmv/spmv_bench_mkl \
  data/synthetic/syn_n250000_avg64.csr --out results/example_mkl.csv --reps 10 --warmup 3 --threads 40
```

`scripts/run_suite.sh` wraps the complete three-round CPU and GPU suites used for
the report:

```bash
bash spmv_opt/scripts/run_suite.sh cpu 40 3
bash spmv_opt/scripts/run_suite.sh gpu 3
```

Each benchmark first computes a CPU scalar reference (`csr_spmv_scalar`) and
records the relative L2 error of every kernel. CSV columns:
`matrix,nrows,ncols,nnz,kernel,threads,reps,median_s,min_s,max_s,gflops,gbps_compulsory,rel_l2,max_rel_err`.

## Kernels

- `csr_scalar` — one thread, row loop (baseline).
- `csr_scalar_omp_{static,dynamic}` — row-parallel scalar OpenMP kernels.
- `csr_avx512` — one row per invocation: 16-wide `_mm512_i32gather_pd` +
  FMA, two accumulators, scalar tail. It is a gather-based vectorization; on
  irregular rows the gather cost can dominate (measured, not assumed).
- `csr_avx512_omp_{static,dynamic}` — AVX-512 rows over 40 OpenMP threads.
- `sell_c{8,16,32}_omp` — SELL-C: sort rows by length, chunk C rows, pad slots,
  vector across C rows with OpenMP (C=8/16/32). Padding values/indices are 0.
- `gpu_thread_per_row`, `gpu_warp32_per_row` — CUDA baselines: one thread or one
  32-lane warp per row.
- `gpu_subwarp{4,8,16}` — sub-warp per row with a masked warp shuffle reduction.
  `G` is the number of lanes cooperating on one row. This parameter controls the
  trade-off between coalescing, reduction cost, and inactive lanes for skewed
  row-length distributions.

All kernels were checked against `csr_spmv_scalar` on every matrix: the observed
relative L2 error was ≤ 1e-15 (the benchmark prints it in the CSV).

## Metrics and Roofline model

- `gflops = 2 * nnz / median_s`
- `gbps_compulsory = (12*nnz + 8*(nrows+1) + 8*nrows) / median_s`
  (values 8 B + column index 4 B + row pointer + y write; **x reads are
  intentionally excluded from the compulsory model** because x is cache-resident
  for many test matrices and would otherwise double count cache reuse).
- Operational intensity used for the Roofline comparison: `2*nnz / compulsory_bytes`.
- Empirical bandwidth roofs are STREAM-like Triad results on the same machine:
  **98.66 GB/s CPU (40 threads)** and **225.21 GB/s T4**. The report discusses
  why a few observed points can be slightly above the empirical STREAM line
  (cache reuse of previously read matrix data / x and incomplete saturation of
  a short STREAM-like kernel), so the line is an empirical reference, not a hard
  theorem.

The report's headline results are summarized in the top-level README and
`results/summary/headline.csv` in the materials repository.

## Selected results (3-round medians)

| Workload | CPU scalar baseline | Best CPU (40 threads) | Best GPU (T4, 1590 MHz) |
|---|---:|---:|---:|
| HPCG 64^3 (262,144 rows; 6,859,000 nnz) | 1.48 GFLOP/s | 22.26 GFLOP/s (`csr_avx512_omp_static`) | 34.13 GFLOP/s (`gpu_subwarp4`) |
| synthetic avg64 (n=250k) | 0.39 GFLOP/s | 9.27 GFLOP/s (`csr_avx512_omp_dynamic`) | 31.74 GFLOP/s (`gpu_subwarp16`) |
| SuiteSparse web-Google | 0.34 GFLOP/s | 6.71 GFLOP/s (`csr_scalar_omp_static`) | 7.80 GFLOP/s (`gpu_subwarp8`) |

Geometric mean CPU speed-up over the 1-thread scalar baseline is 15.46× across
14 workloads; geometric mean GPU speed-up over the GPU thread-per-row baseline
is 2.33×. These numbers are descriptive of this machine and these inputs, not a
claim about all HPCG installations.

## License and attribution

The additions in this directory are intended to be distributed under the same
BSD-3-Clause license as HPCG (see the repository `LICENSE` file). The seven real
matrices are from the SuiteSparse Matrix Collection (CC-BY-4.0; citation in
`materials/docs/data_sources.md`); the HPCG matrix is generated by HPCG itself.
