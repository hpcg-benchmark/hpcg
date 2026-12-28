// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// External GPU baseline: NVIDIA cuSPARSE generic CSR SpMV (CUDA 12.x).
// Uses the same CSR binary, x vector, warm-up/timing and correctness check as
// spmv_bench_gpu. This is an informative baseline, not part of the core module.
#include "spmv_opt/spmv.hpp"

#include <cusparse.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#define CUDA_CHECK(expr)                                                           \
  do {                                                                             \
    cudaError_t _e = (expr);                                                       \
    if (_e != cudaSuccess) {                                                       \
      std::ostringstream _oss;                                                     \
      _oss << "CUDA error " << static_cast<int>(_e) << " (" << cudaGetErrorName(_e) \
           << "): " << cudaGetErrorString(_e) << " at " << __FILE__ << ":" << __LINE__; \
      throw std::runtime_error(_oss.str());                                        \
    }                                                                              \
  } while (0)

#define CSP_CHECK(expr)                                                            \
  do {                                                                             \
    cusparseStatus_t _s = (expr);                                                  \
    if (_s != CUSPARSE_STATUS_SUCCESS) {                                           \
      std::ostringstream _oss;                                                     \
      _oss << "cuSPARSE error " << static_cast<int>(_s) << " at " << __FILE__ << ":" << __LINE__; \
      throw std::runtime_error(_oss.str());                                        \
    }                                                                              \
  } while (0)

static std::string quote(const std::string &s) {
  std::string r = "\"";
  for (char c : s) { if (c == '"') r += '"'; r += c; }
  return r + "\"";
}

int main(int argc, char **argv) {
  try {
    std::string matrix, out = "cusparse_results.csv";
    int reps = 10, warmup = 3;
    if (argc >= 2 && argv[1][0] != '-') matrix = argv[1];
    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      auto next = [&]() -> std::string {
        if (i + 1 >= argc) throw std::runtime_error("missing value after " + a);
        return argv[++i];
      };
      if (a == "--out") out = next();
      else if (a == "--reps") reps = std::stoi(next());
      else if (a == "--warmup") warmup = std::stoi(next());
      else if (a == "--matrix") matrix = next();
    }
    if (matrix.empty()) throw std::runtime_error("usage: spmv_bench_cusparse matrix.csr --out file.csv");
    const spmv_opt::CsrMatrix A = spmv_opt::load_csr_binary(matrix);
    std::vector<double> x(static_cast<std::size_t>(A.ncols));
    for (std::int32_t i = 0; i < A.ncols; ++i)
      x[static_cast<std::size_t>(i)] = std::sin(0.001 * static_cast<double>(i)) + 1.25;
    std::vector<double> y_ref(static_cast<std::size_t>(A.nrows), 0.0);
    spmv_opt::csr_spmv_scalar(A, x.data(), y_ref.data());

    double *d_x = nullptr, *d_y = nullptr, *d_values = nullptr;
    long long *d_row_ptr = nullptr;
    std::int64_t *d_col_idx = nullptr;
    std::vector<std::int64_t> col_idx_64(A.col_idx.begin(), A.col_idx.end());
    CUDA_CHECK(cudaMalloc(&d_x, sizeof(double) * x.size()));
    CUDA_CHECK(cudaMalloc(&d_y, sizeof(double) * static_cast<std::size_t>(A.nrows)));
    CUDA_CHECK(cudaMalloc(&d_values, sizeof(double) * static_cast<std::size_t>(A.nnz)));
    CUDA_CHECK(cudaMalloc(&d_row_ptr, sizeof(long long) * A.row_ptr.size()));
    CUDA_CHECK(cudaMalloc(&d_col_idx, sizeof(std::int64_t) * static_cast<std::size_t>(A.nnz)));
    CUDA_CHECK(cudaMemcpy(d_x, x.data(), sizeof(double) * x.size(), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d_values, A.values.data(), sizeof(double) * static_cast<std::size_t>(A.nnz), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d_col_idx, col_idx_64.data(), sizeof(std::int64_t) * static_cast<std::size_t>(A.nnz), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d_row_ptr, A.row_ptr.data(), sizeof(long long) * A.row_ptr.size(), cudaMemcpyHostToDevice));

    cusparseHandle_t handle = nullptr;
    cusparseSpMatDescr_t matA = nullptr;
    cusparseDnVecDescr_t vecX = nullptr, vecY = nullptr;
    CSP_CHECK(cusparseCreate(&handle));
    CSP_CHECK(cusparseCreateCsr(&matA, A.nrows, A.ncols, A.nnz, d_row_ptr, d_col_idx, d_values,
                                CUSPARSE_INDEX_64I, CUSPARSE_INDEX_64I,
                                CUSPARSE_INDEX_BASE_ZERO, CUDA_R_64F));
    CSP_CHECK(cusparseCreateDnVec(&vecX, A.ncols, d_x, CUDA_R_64F));
    CSP_CHECK(cusparseCreateDnVec(&vecY, A.nrows, d_y, CUDA_R_64F));
    double alpha = 1.0, beta = 0.0;
    const cusparseOperation_t op = CUSPARSE_OPERATION_NON_TRANSPOSE;
    const cusparseSpMVAlg_t alg = CUSPARSE_SPMV_ALG_DEFAULT;
    std::size_t buffer_size = 0;
    CSP_CHECK(cusparseSpMV_bufferSize(handle, op, &alpha, matA, vecX, &beta, vecY,
                                      CUDA_R_64F, alg, &buffer_size));
    void *d_buffer = nullptr;
    if (buffer_size > 0) CUDA_CHECK(cudaMalloc(&d_buffer, buffer_size));

    auto launch = [&]() {
      CSP_CHECK(cusparseSpMV(handle, op, &alpha, matA, vecX, &beta, vecY,
                             CUDA_R_64F, alg, d_buffer));
    };
    for (int w = 0; w < warmup; ++w) launch();
    CUDA_CHECK(cudaDeviceSynchronize());
    std::vector<float> ms;
    cudaEvent_t e0, e1;
    CUDA_CHECK(cudaEventCreate(&e0)); CUDA_CHECK(cudaEventCreate(&e1));
    for (int r = 0; r < reps; ++r) {
      CUDA_CHECK(cudaEventRecord(e0)); launch();
      CUDA_CHECK(cudaEventRecord(e1)); CUDA_CHECK(cudaEventSynchronize(e1));
      float t = 0; CUDA_CHECK(cudaEventElapsedTime(&t, e0, e1)); ms.push_back(t);
    }
    CUDA_CHECK(cudaEventDestroy(e0)); CUDA_CHECK(cudaEventDestroy(e1));
    std::sort(ms.begin(), ms.end());
    const double med = ms[ms.size() / 2] * 1e-3;
    std::vector<double> y(static_cast<std::size_t>(A.nrows));
    CUDA_CHECK(cudaMemcpy(y.data(), d_y, sizeof(double) * y.size(), cudaMemcpyDeviceToHost));
    double num = 0, den = 0, max_abs = 0, max_rel = 0;
    for (std::int32_t i = 0; i < A.nrows; ++i) {
      double d = y[static_cast<std::size_t>(i)] - y_ref[static_cast<std::size_t>(i)];
      num += d * d; den += y_ref[static_cast<std::size_t>(i)] * y_ref[static_cast<std::size_t>(i)];
      max_abs = std::max(max_abs, std::abs(d));
      max_rel = std::max(max_rel, std::abs(d) / (1.0 + std::abs(y_ref[static_cast<std::size_t>(i)])));
    }
    const double rel_l2 = std::sqrt(num / std::max(den, 1e-300));
    const double bytes = spmv_opt::compulsory_bytes(A);
    std::ofstream f(out, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + out);
    f << "matrix,nrows,ncols,nnz,kernel,blocks,block_threads,reps,median_s,min_s,max_s,"
         "gflops,gbps_compulsory,rel_l2,max_rel_err\n";
    f << std::setprecision(10) << quote(matrix) << ',' << A.nrows << ',' << A.ncols << ',' << A.nnz
      << ",\"cusparse_spmv_default\",0,0," << reps << ',' << med << ','
      << ms.front() * 1e-3 << ',' << ms.back() * 1e-3 << ','
      << 2.0 * A.nnz / med / 1e9 << ',' << bytes / med / 1e9 << ','
      << rel_l2 << ',' << max_rel << '\n';
    std::cout << std::left << std::setw(24) << "cusparse_spmv_default" << " median=" << std::setprecision(6)
              << med << " s  " << 2.0 * A.nnz / med / 1e9 << " GFLOP/s  relL2=" << rel_l2 << '\n';
    cusparseDestroyDnVec(vecX); cusparseDestroyDnVec(vecY); cusparseDestroySpMat(matA);
    cusparseDestroy(handle);
    if (d_buffer) cudaFree(d_buffer);
    cudaFree(d_x); cudaFree(d_y); cudaFree(d_values); cudaFree(d_row_ptr); cudaFree(d_col_idx);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
