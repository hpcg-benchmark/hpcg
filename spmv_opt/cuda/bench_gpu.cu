// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// CUDA SpMV experiments for the course project. Build with -DSPMV_OPT_ENABLE_CUDA=ON.
// Compares a thread-per-row baseline with warp-per-row and sub-warp
// (G=4,8,16) row-parallel CSR SpMV on an NVIDIA T4 (sm_75).
#include "spmv_opt/spmv.hpp"

#include <cuda_runtime.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#define CUDA_CHECK(expr)                                                          \
  do {                                                                            \
    cudaError_t _e = (expr);                                                      \
    if (_e != cudaSuccess) {                                                      \
      std::ostringstream _oss;                                                   \
      _oss << "CUDA error " << static_cast<int>(_e) << " (" << cudaGetErrorName(_e) \
           << "): " << cudaGetErrorString(_e) << " at " << __FILE__ << ":" << __LINE__; \
      throw std::runtime_error(_oss.str());                                       \
    }                                                                             \
  } while (0)

using spmv_opt::CsrMatrix;

namespace {

__global__ void csr_thread_per_row(std::int32_t n,
                                   const long long *__restrict__ row_ptr,
                                   const std::int32_t *__restrict__ col_idx,
                                   const double *__restrict__ values,
                                   const double *__restrict__ x,
                                   double *__restrict__ y) {
  for (std::int32_t row = blockIdx.x * blockDim.x + threadIdx.x; row < n;
       row += blockDim.x * gridDim.x) {
    double sum = 0.0;
    const long long b = row_ptr[row];
    const long long e = row_ptr[row + 1];
    for (long long j = b; j < e; ++j) sum += values[j] * x[col_idx[j]];
    y[row] = sum;
  }
}

__global__ void csr_warp_per_row(std::int32_t n,
                                 const long long *__restrict__ row_ptr,
                                 const std::int32_t *__restrict__ col_idx,
                                 const double *__restrict__ values,
                                 const double *__restrict__ x,
                                 double *__restrict__ y) {
  const int lane = threadIdx.x & 31;
  const int warp_in_block = threadIdx.x >> 5;
  const int global_warp = blockIdx.x * (blockDim.x >> 5) + warp_in_block;
  if (global_warp >= n) return;
  const long long b = row_ptr[global_warp];
  const long long e = row_ptr[global_warp + 1];
  double sum = 0.0;
  for (long long j = b + lane; j < e; j += 32)
    sum += values[j] * __ldg(x + col_idx[j]);
  for (int offset = 16; offset > 0; offset >>= 1)
    sum += __shfl_down_sync(0xffffffffu, sum, offset);
  if (lane == 0) y[global_warp] = sum;
}

template <int G>
__global__ void csr_subwarp_per_row(std::int32_t n,
                                    const long long *__restrict__ row_ptr,
                                    const std::int32_t *__restrict__ col_idx,
                                    const double *__restrict__ values,
                                    const double *__restrict__ x,
                                    double *__restrict__ y) {
  static_assert(G == 4 || G == 8 || G == 16, "G must be 4, 8, or 16");
  const int lane_in_warp = threadIdx.x & 31;
  const int global_group = blockIdx.x * (blockDim.x / G) + threadIdx.x / G;
  if (global_group >= n) return;
  const int lane = lane_in_warp % G;
  const int group_in_warp = lane_in_warp / G;
  const unsigned mask = ((1u << G) - 1u) << (group_in_warp * G);
  const long long b = row_ptr[global_group];
  const long long e = row_ptr[global_group + 1];
  double sum = 0.0;
  for (long long j = b + lane; j < e; j += G)
    sum += values[j] * __ldg(x + col_idx[j]);
  for (int offset = G / 2; offset > 0; offset >>= 1)
    sum += __shfl_down_sync(mask, sum, offset, G);
  if (lane == 0) y[global_group] = sum;
}

struct Options {
  std::string matrix;
  std::string out = "gpu_results.csv";
  int reps = 10;
  int warmup = 3;
  std::string kernels = "all";
};

Options parse_args(int argc, char **argv) {
  Options o;
  if (argc >= 2 && argv[1][0] != '-') o.matrix = argv[1];
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) throw std::runtime_error("missing value after " + a);
      return argv[++i];
    };
    if (a == "--matrix") o.matrix = next();
    else if (a == "--out") o.out = next();
    else if (a == "--reps") o.reps = std::stoi(next());
    else if (a == "--warmup") o.warmup = std::stoi(next());
    else if (a == "--kernels") o.kernels = next();
  }
  if (o.matrix.empty()) throw std::runtime_error("missing matrix path");
  return o;
}

bool want(const Options &o, const std::string &name) {
  if (o.kernels == "all") return true;
  std::stringstream ss(o.kernels);
  std::string item;
  while (std::getline(ss, item, ',')) if (item == name) return true;
  return false;
}

std::string quote(const std::string &s) {
  std::string r = "\"";
  for (char c : s) { if (c == '"') r += '"'; r += c; }
  return r + "\"";
}

struct DeviceBuf {
  double *x = nullptr, *y = nullptr;
  long long *row_ptr = nullptr;
  std::int32_t *col_idx = nullptr;
  double *values = nullptr;
  std::size_t nnz = 0;
  ~DeviceBuf() {
    if (x) cudaFree(x);
    if (y) cudaFree(y);
    if (row_ptr) cudaFree(row_ptr);
    if (col_idx) cudaFree(col_idx);
    if (values) cudaFree(values);
  }
};

template <typename Launch>
void run_kernel(std::ofstream &out, const Options &o, const CsrMatrix &A,
                const std::string &name, int blocks, int block_threads,
                DeviceBuf &d, Launch launch, const std::vector<double> &y_ref,
                double compulsory_bytes) {
  for (int w = 0; w < o.warmup; ++w) launch();
  CUDA_CHECK(cudaDeviceSynchronize());
  std::vector<float> ms;
  ms.reserve(static_cast<std::size_t>(o.reps));
  cudaEvent_t ev0, ev1;
  CUDA_CHECK(cudaEventCreate(&ev0));
  CUDA_CHECK(cudaEventCreate(&ev1));
  for (int r = 0; r < o.reps; ++r) {
    CUDA_CHECK(cudaEventRecord(ev0));
    launch();
    CUDA_CHECK(cudaEventRecord(ev1));
    CUDA_CHECK(cudaEventSynchronize(ev1));
    float elapsed = 0.0f;
    CUDA_CHECK(cudaEventElapsedTime(&elapsed, ev0, ev1));
    ms.push_back(elapsed);
  }
  CUDA_CHECK(cudaEventDestroy(ev0));
  CUDA_CHECK(cudaEventDestroy(ev1));
  std::sort(ms.begin(), ms.end());
  const double median = static_cast<double>(ms[ms.size() / 2]) * 1e-3;
  const double min_t = static_cast<double>(ms.front()) * 1e-3;
  const double max_t = static_cast<double>(ms.back()) * 1e-3;
  std::vector<double> h(A.nrows, 0.0);
  CUDA_CHECK(cudaMemcpy(h.data(), d.y, sizeof(double) * static_cast<std::size_t>(A.nrows),
                        cudaMemcpyDeviceToHost));
  double num = 0.0, den = 0.0, max_abs = 0.0, max_rel = 0.0;
  for (std::int32_t i = 0; i < A.nrows; ++i) {
    const double diff = h[static_cast<std::size_t>(i)] - y_ref[static_cast<std::size_t>(i)];
    num += diff * diff;
    den += y_ref[static_cast<std::size_t>(i)] * y_ref[static_cast<std::size_t>(i)];
    max_abs = std::max(max_abs, std::abs(diff));
    max_rel = std::max(max_rel, std::abs(diff) / (1.0 + std::abs(y_ref[static_cast<std::size_t>(i)])));
  }
  const double rel_l2 = std::sqrt(num / std::max(den, 1e-300));
  const double gflops = 2.0 * static_cast<double>(A.nnz) / median / 1e9;
  const double gbps = compulsory_bytes / median / 1e9;
  out << quote(o.matrix) << ',' << A.nrows << ',' << A.ncols << ',' << A.nnz << ','
      << quote(name) << ',' << blocks << ',' << block_threads << ',' << o.reps << ','
      << std::setprecision(10) << median << ',' << min_t << ',' << max_t << ','
      << gflops << ',' << gbps << ',' << rel_l2 << ',' << max_rel << '\n';
  std::cout << std::left << std::setw(26) << name << " blocks=" << std::setw(6) << blocks
            << " block=" << std::setw(4) << block_threads << " median=" << std::setw(12)
            << std::setprecision(6) << median << " s  " << std::setw(10) << gflops
            << " GFLOP/s  " << std::setw(9) << gbps << " GB/s  relL2=" << rel_l2 << '\n';
}

} // namespace

int main(int argc, char **argv) {
  try {
    const Options o = parse_args(argc, argv);
    const CsrMatrix A = spmv_opt::load_csr_binary(o.matrix);
    int dev = 0;
    cudaDeviceProp prop{};
    CUDA_CHECK(cudaGetDeviceProperties(&prop, dev));
    std::cout << "device=" << prop.name << " sm_" << prop.major << prop.minor
              << " SMs=" << prop.multiProcessorCount << " globalMem=" << prop.totalGlobalMem
              << "\nmatrix=" << o.matrix << " nrows=" << A.nrows << " nnz=" << A.nnz
              << " reps=" << o.reps << " warmup=" << o.warmup << "\n";

    std::vector<double> x(static_cast<std::size_t>(A.ncols));
    for (std::int32_t i = 0; i < A.ncols; ++i)
      x[static_cast<std::size_t>(i)] = std::sin(0.001 * static_cast<double>(i)) + 1.25;
    std::vector<double> y_ref(static_cast<std::size_t>(A.nrows), 0.0);
    spmv_opt::csr_spmv_scalar(A, x.data(), y_ref.data());

    DeviceBuf d;
    d.nnz = static_cast<std::size_t>(A.nnz);
    CUDA_CHECK(cudaMalloc(&d.x, sizeof(double) * x.size()));
    CUDA_CHECK(cudaMalloc(&d.y, sizeof(double) * static_cast<std::size_t>(A.nrows)));
    CUDA_CHECK(cudaMalloc(&d.row_ptr, sizeof(long long) * A.row_ptr.size()));
    CUDA_CHECK(cudaMalloc(&d.col_idx, sizeof(std::int32_t) * d.nnz));
    CUDA_CHECK(cudaMalloc(&d.values, sizeof(double) * d.nnz));
    CUDA_CHECK(cudaMemcpy(d.x, x.data(), sizeof(double) * x.size(), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d.values, A.values.data(), sizeof(double) * d.nnz, cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d.col_idx, A.col_idx.data(), sizeof(std::int32_t) * d.nnz, cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d.row_ptr, A.row_ptr.data(), sizeof(long long) * A.row_ptr.size(),
                          cudaMemcpyHostToDevice));
    const double bytes = spmv_opt::compulsory_bytes(A);
    std::ofstream out(o.out, std::ios::binary);
    if (!out) throw std::runtime_error("cannot open " + o.out);
    out << "matrix,nrows,ncols,nnz,kernel,blocks,block_threads,reps,median_s,min_s,max_s,"
           "gflops,gbps_compulsory,rel_l2,max_rel_err\n";
    out << std::setprecision(10);

    const int threads = 256;
    if (want(o, "gpu_thread_per_row")) {
      const int blocks = (A.nrows + threads - 1) / threads;
      run_kernel(out, o, A, "gpu_thread_per_row", blocks, threads, d,
                 [&]() { csr_thread_per_row<<<blocks, threads>>>(A.nrows, d.row_ptr, d.col_idx, d.values, d.x, d.y); },
                 y_ref, bytes);
    }
    if (want(o, "gpu_warp32_per_row")) {
      const int warps_per_block = threads / 32;
      const int blocks = (A.nrows + warps_per_block - 1) / warps_per_block;
      run_kernel(out, o, A, "gpu_warp32_per_row", blocks, threads, d,
                 [&]() { csr_warp_per_row<<<blocks, threads>>>(A.nrows, d.row_ptr, d.col_idx, d.values, d.x, d.y); },
                 y_ref, bytes);
    }
    if (want(o, "gpu_subwarp16")) {
      const int groups = threads / 16;
      const int blocks = (A.nrows + groups - 1) / groups;
      run_kernel(out, o, A, "gpu_subwarp16", blocks, threads, d,
                 [&]() { csr_subwarp_per_row<16><<<blocks, threads>>>(A.nrows, d.row_ptr, d.col_idx, d.values, d.x, d.y); },
                 y_ref, bytes);
    }
    if (want(o, "gpu_subwarp8")) {
      const int groups = threads / 8;
      const int blocks = (A.nrows + groups - 1) / groups;
      run_kernel(out, o, A, "gpu_subwarp8", blocks, threads, d,
                 [&]() { csr_subwarp_per_row<8><<<blocks, threads>>>(A.nrows, d.row_ptr, d.col_idx, d.values, d.x, d.y); },
                 y_ref, bytes);
    }
    if (want(o, "gpu_subwarp4")) {
      const int groups = threads / 4;
      const int blocks = (A.nrows + groups - 1) / groups;
      run_kernel(out, o, A, "gpu_subwarp4", blocks, threads, d,
                 [&]() { csr_subwarp_per_row<4><<<blocks, threads>>>(A.nrows, d.row_ptr, d.col_idx, d.values, d.x, d.y); },
                 y_ref, bytes);
    }
    CUDA_CHECK(cudaGetLastError());
    out.close();
    std::cout << "wrote " << o.out << "\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
