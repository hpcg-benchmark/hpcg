// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
// STREAM-like triad bandwidth on the GPU: a[i] = b[i] + scalar*c[i].
#include <cuda_runtime.h>
#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#define CK(x) do { cudaError_t e=(x); if(e!=cudaSuccess){ std::cerr<<cudaGetErrorString(e)<<"\n"; return 1; } } while(0)

__global__ void triad(const double *__restrict__ b, const double *__restrict__ c,
                      double *__restrict__ a, double scalar, std::int64_t n) {
  std::int64_t i = static_cast<std::int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  const std::int64_t stride = static_cast<std::int64_t>(gridDim.x) * blockDim.x;
  for (; i < n; i += stride) a[i] = b[i] + scalar * c[i];
}

int main(int argc, char **argv) {
  const std::int64_t n = argc > 1 ? std::stoll(argv[1]) : (1LL << 26);
  const int reps = argc > 2 ? std::stoi(argv[2]) : 20;
  double *a = nullptr, *b = nullptr, *c = nullptr;
  CK(cudaMalloc(&a, sizeof(double) * n));
  CK(cudaMalloc(&b, sizeof(double) * n));
  CK(cudaMalloc(&c, sizeof(double) * n));
  std::vector<double> hb(static_cast<std::size_t>(n)), hc(static_cast<std::size_t>(n));
  for (std::int64_t i = 0; i < n; ++i) { hb[i] = 1.0; hc[i] = 2.0; }
  CK(cudaMemcpy(b, hb.data(), sizeof(double) * n, cudaMemcpyHostToDevice));
  CK(cudaMemcpy(c, hc.data(), sizeof(double) * n, cudaMemcpyHostToDevice));
  const int block = 256;
  const int grid = 40 * 8;
  for (int i = 0; i < 3; ++i) triad<<<grid, block>>>(b, c, a, 3.0, n);
  CK(cudaDeviceSynchronize());
  std::vector<float> ms;
  cudaEvent_t e0, e1;
  CK(cudaEventCreate(&e0)); CK(cudaEventCreate(&e1));
  for (int r = 0; r < reps; ++r) {
    CK(cudaEventRecord(e0));
    triad<<<grid, block>>>(b, c, a, 3.0, n);
    CK(cudaEventRecord(e1));
    CK(cudaEventSynchronize(e1));
    float t = 0; CK(cudaEventElapsedTime(&t, e0, e1));
    ms.push_back(t);
  }
  CK(cudaEventDestroy(e0)); CK(cudaEventDestroy(e1));
  std::sort(ms.begin(), ms.end());
  const double med = static_cast<double>(ms[ms.size() / 2]) * 1e-3;
  const double bytes = 24.0 * static_cast<double>(n);
  std::cout << std::fixed << std::setprecision(6) << "n=" << n << " reps=" << reps
            << " median_s=" << med << " GBps=" << bytes / med / 1e9
            << " GFLOPs=" << 2.0 * static_cast<double>(n) / med / 1e9 << "\n";
  return 0;
}
