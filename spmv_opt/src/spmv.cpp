// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
#include "spmv_opt/spmv.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>

#ifdef _OPENMP
#include <omp.h>
#endif

#if defined(__AVX512F__)
#include <immintrin.h>
#endif

namespace spmv_opt {
namespace {

inline double dot_row_scalar(const double *v, const std::int32_t *c,
                             std::int64_t begin, std::int64_t end,
                             const double *x) {
  double sum = 0.0;
  for (std::int64_t j = begin; j < end; ++j) sum += v[j] * x[c[j]];
  return sum;
}

int resolve_threads(int threads) {
#ifdef _OPENMP
  return threads > 0 ? threads : omp_get_max_threads();
#else
  (void)threads;
  return 1;
#endif
}

template <typename RowKernel>
void csr_omp_impl(const CsrMatrix &A, const double *x, double *y, int threads,
                  bool dynamic, RowKernel kernel) {
  const int nt = resolve_threads(threads);
  const std::int32_t n = A.nrows;
#ifdef _OPENMP
  if (dynamic) {
#pragma omp parallel for schedule(dynamic, 64) num_threads(nt)
    for (std::int32_t i = 0; i < n; ++i) {
      const std::int64_t b = A.row_ptr[static_cast<std::size_t>(i)];
      const std::int64_t e = A.row_ptr[static_cast<std::size_t>(i) + 1];
      y[i] = kernel(A.values.data(), A.col_idx.data(), b, e, x);
    }
  } else {
#pragma omp parallel for schedule(static) num_threads(nt)
    for (std::int32_t i = 0; i < n; ++i) {
      const std::int64_t b = A.row_ptr[static_cast<std::size_t>(i)];
      const std::int64_t e = A.row_ptr[static_cast<std::size_t>(i) + 1];
      y[i] = kernel(A.values.data(), A.col_idx.data(), b, e, x);
    }
  }
#else
  (void)dynamic;
  (void)nt;
  for (std::int32_t i = 0; i < n; ++i) {
    const std::int64_t b = A.row_ptr[static_cast<std::size_t>(i)];
    const std::int64_t e = A.row_ptr[static_cast<std::size_t>(i) + 1];
    y[i] = kernel(A.values.data(), A.col_idx.data(), b, e, x);
  }
#endif
}

#if defined(__AVX512F__)
// Vectorizes inside a row. AVX-512 gather handles the indirect x accesses.
inline double dot_row_avx512(const double *v, const std::int32_t *c,
                             std::int64_t begin, std::int64_t end,
                             const double *x) {
  __m512d acc0 = _mm512_setzero_pd();
  __m512d acc1 = _mm512_setzero_pd();
  std::int64_t j = begin;
  for (; j + 16 <= end; j += 16) {
    __m256i c0 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(c + j));
    __m256i c1 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(c + j + 8));
    __m512d x0 = _mm512_i32gather_pd(c0, x, 8);
    __m512d x1 = _mm512_i32gather_pd(c1, x, 8);
    acc0 = _mm512_fmadd_pd(_mm512_loadu_pd(v + j), x0, acc0);
    acc1 = _mm512_fmadd_pd(_mm512_loadu_pd(v + j + 8), x1, acc1);
  }
  for (; j + 8 <= end; j += 8) {
    __m256i c0 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(c + j));
    __m512d x0 = _mm512_i32gather_pd(c0, x, 8);
    acc0 = _mm512_fmadd_pd(_mm512_loadu_pd(v + j), x0, acc0);
  }
  double sum = _mm512_reduce_add_pd(_mm512_add_pd(acc0, acc1));
  for (; j < end; ++j) sum += v[j] * x[c[j]];
  return sum;
}
#endif

// SELL-C kernel, templated on C (must be a multiple of 8).
template <int C>
void sell_c_spmv_impl(const SellCMatrix &A, const double *x, double *y,
                      int threads) {
#if defined(__AVX512F__)
  constexpr int V = C / 8;
  const int nt = resolve_threads(threads);
  const std::int64_t nchunks = static_cast<std::int64_t>(A.chunks.size());
#ifdef _OPENMP
#pragma omp parallel for schedule(static) num_threads(nt)
#endif
  for (std::int64_t ci = 0; ci < nchunks; ++ci) {
    const SellCChunk &ch = A.chunks[static_cast<std::size_t>(ci)];
    __m512d acc[V];
    for (int q = 0; q < V; ++q) acc[q] = _mm512_setzero_pd();
    const std::size_t base = static_cast<std::size_t>(ch.offset);
    for (std::int32_t t = 0; t < ch.max_len; ++t) {
      const std::size_t slot = base + static_cast<std::size_t>(t) * C;
      for (int q = 0; q < V; ++q) {
        const __m256i idx = _mm256_loadu_si256(
            reinterpret_cast<const __m256i *>(A.col_idx.data() + slot + q * 8));
        const __m512d xv = _mm512_i32gather_pd(idx, x, 8);
        acc[q] = _mm512_fmadd_pd(_mm512_loadu_pd(A.values.data() + slot + q * 8),
                                 xv, acc[q]);
      }
    }
    alignas(64) double sums[C];
    for (int q = 0; q < V; ++q) _mm512_store_pd(sums + q * 8, acc[q]);
    for (std::int32_t r = 0; r < ch.rows; ++r) {
      y[A.row_ids[static_cast<std::size_t>(ci) * C + r]] = sums[r];
    }
  }
#else
  (void)x;
  (void)y;
  (void)threads;
  throw std::runtime_error("SELL-C kernel requires AVX-512F at compile time");
#endif
}

} // namespace

bool avx512_compiled() {
#if defined(__AVX512F__)
  return true;
#else
  return false;
#endif
}

void csr_spmv_scalar(const CsrMatrix &A, const double *x, double *y) {
  const std::int32_t n = A.nrows;
  for (std::int32_t i = 0; i < n; ++i) {
    const std::int64_t b = A.row_ptr[static_cast<std::size_t>(i)];
    const std::int64_t e = A.row_ptr[static_cast<std::size_t>(i) + 1];
    y[i] = dot_row_scalar(A.values.data(), A.col_idx.data(), b, e, x);
  }
}

void csr_spmv_scalar_omp(const CsrMatrix &A, const double *x, double *y,
                         int threads, bool dynamic) {
  csr_omp_impl(A, x, y, threads, dynamic, &dot_row_scalar);
}

void csr_spmv_avx512(const CsrMatrix &A, const double *x, double *y) {
#if defined(__AVX512F__)
  const std::int32_t n = A.nrows;
  for (std::int32_t i = 0; i < n; ++i) {
    const std::int64_t b = A.row_ptr[static_cast<std::size_t>(i)];
    const std::int64_t e = A.row_ptr[static_cast<std::size_t>(i) + 1];
    y[i] = dot_row_avx512(A.values.data(), A.col_idx.data(), b, e, x);
  }
#else
  csr_spmv_scalar(A, x, y);
#endif
}

void csr_spmv_avx512_omp(const CsrMatrix &A, const double *x, double *y,
                         int threads, bool dynamic) {
#if defined(__AVX512F__)
  csr_omp_impl(A, x, y, threads, dynamic, &dot_row_avx512);
#else
  csr_spmv_scalar_omp(A, x, y, threads, dynamic);
#endif
}

SellCMatrix build_sell_c(const CsrMatrix &A, std::int32_t C) {
  if (C <= 0 || C % 8 != 0 || C > 64) {
    throw std::invalid_argument("SELL-C requires C in {8,16,24,32,40,48,56,64}");
  }
  SellCMatrix S;
  S.nrows = A.nrows;
  S.ncols = A.ncols;
  S.C = C;
  S.nnz = A.nnz;
  std::vector<std::int32_t> order(static_cast<std::size_t>(A.nrows));
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](std::int32_t a, std::int32_t b) {
    return A.row_length(a) > A.row_length(b);
  });
  const std::size_t nchunks =
      (static_cast<std::size_t>(A.nrows) + static_cast<std::size_t>(C) - 1) /
      static_cast<std::size_t>(C);
  S.row_ids.assign(nchunks * static_cast<std::size_t>(C), -1);
  S.chunks.reserve(nchunks);
  for (std::size_t ci = 0; ci < nchunks; ++ci) {
    const std::size_t start = ci * static_cast<std::size_t>(C);
    const std::int32_t rows = static_cast<std::int32_t>(
        std::min<std::size_t>(static_cast<std::size_t>(C), static_cast<std::size_t>(A.nrows) - start));
    std::int32_t max_len = 0;
    for (std::int32_t r = 0; r < rows; ++r) {
      const std::int32_t row = order[start + static_cast<std::size_t>(r)];
      S.row_ids[ci * static_cast<std::size_t>(C) + static_cast<std::size_t>(r)] = row;
      max_len = std::max<std::int32_t>(max_len, static_cast<std::int32_t>(A.row_length(row)));
    }
    SellCChunk ch;
    ch.offset = static_cast<std::int64_t>(S.values.size());
    ch.max_len = max_len;
    ch.rows = rows;
    S.chunks.push_back(ch);
    for (std::int32_t t = 0; t < max_len; ++t) {
      for (std::int32_t r = 0; r < C; ++r) {
        if (r < rows) {
          const std::int32_t row = order[start + static_cast<std::size_t>(r)];
          const std::int64_t b = A.row_ptr[static_cast<std::size_t>(row)];
          const std::int64_t len = A.row_length(row);
          if (t < len) {
            S.values.push_back(A.values[static_cast<std::size_t>(b + t)]);
            S.col_idx.push_back(A.col_idx[static_cast<std::size_t>(b + t)]);
            continue;
          }
        }
        S.values.push_back(0.0);
        S.col_idx.push_back(0);
      }
    }
  }
  return S;
}

void sell_c_spmv(const SellCMatrix &A, const double *x, double *y, int threads) {
#if defined(__AVX512F__)
  switch (A.C) {
    case 8: sell_c_spmv_impl<8>(A, x, y, threads); break;
    case 16: sell_c_spmv_impl<16>(A, x, y, threads); break;
    case 24: sell_c_spmv_impl<24>(A, x, y, threads); break;
    case 32: sell_c_spmv_impl<32>(A, x, y, threads); break;
    case 40: sell_c_spmv_impl<40>(A, x, y, threads); break;
    case 48: sell_c_spmv_impl<48>(A, x, y, threads); break;
    case 56: sell_c_spmv_impl<56>(A, x, y, threads); break;
    case 64: sell_c_spmv_impl<64>(A, x, y, threads); break;
    default: throw std::invalid_argument("unsupported SELL-C C");
  }
#else
  (void)A;
  (void)x;
  (void)y;
  (void)threads;
  throw std::runtime_error("SELL-C kernel requires AVX-512F at compile time");
#endif
}

CsrMatrix load_csr_binary(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open " + path);
  char magic[8];
  in.read(magic, 8);
  if (!in || std::string(magic, 8) != "SPMVCSR1") {
    throw std::runtime_error("bad CSR magic in " + path);
  }
  std::int32_t nrows = 0, ncols = 0;
  std::int64_t nnz = 0;
  in.read(reinterpret_cast<char *>(&nrows), sizeof(nrows));
  in.read(reinterpret_cast<char *>(&ncols), sizeof(ncols));
  in.read(reinterpret_cast<char *>(&nnz), sizeof(nnz));
  if (!in || nrows < 0 || ncols < 0 || nnz < 0) {
    throw std::runtime_error("bad CSR header in " + path);
  }
  CsrMatrix A;
  A.nrows = nrows;
  A.ncols = ncols;
  A.nnz = nnz;
  A.row_ptr.resize(static_cast<std::size_t>(nrows) + 1);
  A.col_idx.resize(static_cast<std::size_t>(nnz));
  A.values.resize(static_cast<std::size_t>(nnz));
  in.read(reinterpret_cast<char *>(A.row_ptr.data()),
          static_cast<std::streamsize>(sizeof(std::int64_t) * A.row_ptr.size()));
  in.read(reinterpret_cast<char *>(A.col_idx.data()),
          static_cast<std::streamsize>(sizeof(std::int32_t) * A.col_idx.size()));
  in.read(reinterpret_cast<char *>(A.values.data()),
          static_cast<std::streamsize>(sizeof(double) * A.values.size()));
  if (!in) throw std::runtime_error("truncated CSR file " + path);
  if (A.row_ptr.back() != nnz) throw std::runtime_error("row_ptr[nrows] != nnz");
  return A;
}

} // namespace spmv_opt
