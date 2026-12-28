// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// STREAM-like triad bandwidth measurement for the host CPU.
// a[i] = b[i] + scalar * c[i], 24 bytes of memory traffic per element.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>
#ifdef _OPENMP
#include <omp.h>
#endif

int main(int argc, char **argv) {
  const std::int64_t n = argc > 1 ? std::stoll(argv[1]) : (1LL << 26); // 64M doubles
  const int reps = argc > 2 ? std::stoi(argv[2]) : 10;
  std::vector<double> a(static_cast<std::size_t>(n)), b(static_cast<std::size_t>(n)),
      c(static_cast<std::size_t>(n));
#ifdef _OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (std::int64_t i = 0; i < n; ++i) {
    b[static_cast<std::size_t>(i)] = 1.0 + 1e-7 * static_cast<double>(i);
    c[static_cast<std::size_t>(i)] = 2.0 - 1e-7 * static_cast<double>(i);
    a[static_cast<std::size_t>(i)] = 0.0;
  }
  const double scalar = 3.0;
  for (int r = 0; r < 2; ++r) {
#ifdef _OPENMP
#pragma omp parallel for schedule(static)
#endif
    for (std::int64_t i = 0; i < n; ++i)
      a[static_cast<std::size_t>(i)] = b[static_cast<std::size_t>(i)] +
                                       scalar * c[static_cast<std::size_t>(i)];
  }
  std::vector<double> times;
  for (int r = 0; r < reps; ++r) {
    const auto t0 = std::chrono::steady_clock::now();
#ifdef _OPENMP
#pragma omp parallel for schedule(static)
#endif
    for (std::int64_t i = 0; i < n; ++i)
      a[static_cast<std::size_t>(i)] = b[static_cast<std::size_t>(i)] +
                                       scalar * c[static_cast<std::size_t>(i)];
    const auto t1 = std::chrono::steady_clock::now();
    times.push_back(std::chrono::duration<double>(t1 - t0).count());
  }
  std::sort(times.begin(), times.end());
  const double med = times[times.size() / 2];
  const double bytes = 24.0 * static_cast<double>(n);
  double check = 0.0;
  for (std::int64_t i = 0; i < n; i += 1000003) check += a[static_cast<std::size_t>(i)];
  std::cout << std::fixed << std::setprecision(6) << "n=" << n << " reps=" << reps
            << " median_s=" << med << " GBps=" << bytes / med / 1e9
            << " GFLOPs=" << 2.0 * static_cast<double>(n) / med / 1e9
            << " check=" << check << "\n";
  return 0;
}
