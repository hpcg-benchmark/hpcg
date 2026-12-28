// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// Portable CSR SpMV experiments for the 2026 course project on
// "SpMV / CSR: vectorization and multithreading" in HPCG.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace spmv_opt {

// Square or rectangular CSR matrix with 0-based column indices.
// nnz == row_ptr[nrows] == col_idx.size() == values.size().
struct CsrMatrix {
  std::int32_t nrows = 0;
  std::int32_t ncols = 0;
  std::int64_t nnz = 0;
  std::vector<std::int64_t> row_ptr;
  std::vector<std::int32_t> col_idx;
  std::vector<double> values;

  std::int64_t row_length(std::int32_t row) const {
    return row_ptr[static_cast<std::size_t>(row) + 1] - row_ptr[static_cast<std::size_t>(row)];
  }
};

// Row-length-sorted SELL-C matrix. Every chunk stores C rows in a
// column-major-like layout: [slot 0: all C rows][slot 1: all C rows]...
// Missing entries (padding) have column 0 and value 0.0, so a gather never
// reads outside x. Only full SIMD-width multiples of rows are supported for
// C (8, 16, 24, 32, ...).
struct SellCChunk {
  std::int64_t offset = 0; // offset in values/col_idx, in elements
  std::int32_t max_len = 0;
  std::int32_t rows = 0;   // actual rows in this chunk (<= C)
};

struct SellCMatrix {
  std::int32_t nrows = 0;
  std::int32_t ncols = 0;
  std::int32_t C = 0;
  std::int64_t nnz = 0; // original nonzeros (excluding padding)
  std::vector<double> values;
  std::vector<std::int32_t> col_idx;
  std::vector<std::int32_t> row_ids; // chunks.size() * C, -1 for padding
  std::vector<SellCChunk> chunks;
};

// Build a row-length-sorted SELL-C matrix. Rows are sorted by decreasing
// length inside every block of C rows. This is the sigma=1 variant of
// SELL-C-sigma (Kreutzer et al., 2014); we document this explicitly.
SellCMatrix build_sell_c(const CsrMatrix &A, std::int32_t C);

// ---------------------------------------------------------------------------
// CSR kernels. All kernels write y[0:nrows] and do not modify x or A.
// ---------------------------------------------------------------------------

// Single-thread scalar baseline (the reference used for correctness checks).
void csr_spmv_scalar(const CsrMatrix &A, const double *x, double *y);

// OpenMP row-parallel scalar SpMV. threads <= 0 means OpenMP default.
// dynamic == false: static schedule; dynamic == true: dynamic schedule.
void csr_spmv_scalar_omp(const CsrMatrix &A, const double *x, double *y,
                         int threads, bool dynamic = false);

// Single-thread row-vectorized AVX-512 SpMV (gather inside each row).
void csr_spmv_avx512(const CsrMatrix &A, const double *x, double *y);

// Row-parallel + AVX-512 vectorized SpMV.
void csr_spmv_avx512_omp(const CsrMatrix &A, const double *x, double *y,
                         int threads, bool dynamic = false);

// SELL-C SpMV using AVX-512 across C rows at once + OpenMP over chunks.
// threads <= 0 means OpenMP default. C must have been built successfully.
void sell_c_spmv(const SellCMatrix &A, const double *x, double *y, int threads);

// True if this translation unit was compiled with AVX-512F enabled.
bool avx512_compiled();

// ---------------------------------------------------------------------------
// Binary dataset I/O. Format (little-endian, native on x86):
//   magic[8] = "SPMVCSR1"
//   int32 nrows, int32 ncols, int64 nnz
//   int64 row_ptr[nrows+1], int32 col_idx[nnz], float64 values[nnz]
// The Python preparation script writes this file.
// ---------------------------------------------------------------------------
CsrMatrix load_csr_binary(const std::string &path);

// Compulsory byte model used for the Roofline plot: matrix values (8B),
// column indices (4B), row pointers (8B each), and y (8B per row).
// It intentionally excludes reads of x (those depend on locality/caching).
inline double compulsory_bytes(const CsrMatrix &A) {
  return 12.0 * static_cast<double>(A.nnz) +
         8.0 * static_cast<double>(A.nrows + 1) +
         8.0 * static_cast<double>(A.nrows);
}

} // namespace spmv_opt
