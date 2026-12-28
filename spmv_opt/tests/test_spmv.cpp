// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
#include "spmv_opt/spmv.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

using spmv_opt::CsrMatrix;

namespace {

int failures = 0;

void check(bool ok, const std::string &what) {
  if (!ok) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

double rel_l2(const std::vector<double> &a, const std::vector<double> &b) {
  double n = 0.0, d = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double diff = a[i] - b[i];
    n += diff * diff;
    d += b[i] * b[i];
  }
  return std::sqrt(n / std::max(d, 1e-300));
}

void test_tiny() {
  CsrMatrix A;
  A.nrows = 3;
  A.ncols = 3;
  A.nnz = 5;
  A.row_ptr = {0, 2, 3, 5};
  A.col_idx = {0, 2, 1, 0, 2};
  A.values = {2.0, 1.0, 3.0, 4.0, 5.0};
  const std::vector<double> x = {1.0, 2.0, 3.0};
  const std::vector<double> expected = {5.0, 6.0, 19.0};
  std::vector<double> y(3, 0.0);
  spmv_opt::csr_spmv_scalar(A, x.data(), y.data());
  check(y == expected, "scalar tiny 3x3");
  for (const int C : {8, 16, 32}) {
    const auto S = spmv_opt::build_sell_c(A, C);
    std::fill(y.begin(), y.end(), 0.0);
    spmv_opt::sell_c_spmv(S, x.data(), y.data(), 2);
    check(rel_l2(y, expected) < 1e-13, "SELL-C tiny C=" + std::to_string(C));
  }
}

void test_random() {
  std::mt19937 rng(20261227u);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  CsrMatrix A;
  A.nrows = 257;
  A.ncols = 193;
  A.row_ptr.push_back(0);
  for (std::int32_t i = 0; i < A.nrows; ++i) {
    const std::int32_t len = (i % 13 == 0) ? 0 : (1 + static_cast<std::int32_t>(rng() % 19));
    for (std::int32_t j = 0; j < len; ++j) {
      A.col_idx.push_back(static_cast<std::int32_t>(rng() % A.ncols));
      A.values.push_back(u(rng));
    }
    A.row_ptr.push_back(static_cast<std::int64_t>(A.col_idx.size()));
  }
  A.nnz = static_cast<std::int64_t>(A.col_idx.size());
  std::vector<double> x(static_cast<std::size_t>(A.ncols));
  for (double &v : x) v = u(rng);
  std::vector<double> y_ref(static_cast<std::size_t>(A.nrows), 0.0);
  spmv_opt::csr_spmv_scalar(A, x.data(), y_ref.data());
  auto check_y = [&](const std::vector<double> &y, const std::string &name) {
    const double e = rel_l2(y, y_ref);
    if (!(e < 1e-12)) std::cerr << name << " rel_l2=" << e << "\n";
    check(e < 1e-12, name + " random correctness");
  };
  std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
  spmv_opt::csr_spmv_scalar_omp(A, x.data(), y.data(), 3, false);
  check_y(y, "csr_scalar_omp static");
  std::fill(y.begin(), y.end(), 0.0);
  spmv_opt::csr_spmv_scalar_omp(A, x.data(), y.data(), 3, true);
  check_y(y, "csr_scalar_omp dynamic");
  if (spmv_opt::avx512_compiled()) {
    std::fill(y.begin(), y.end(), 0.0);
    spmv_opt::csr_spmv_avx512(A, x.data(), y.data());
    check_y(y, "csr_avx512");
    std::fill(y.begin(), y.end(), 0.0);
    spmv_opt::csr_spmv_avx512_omp(A, x.data(), y.data(), 3, false);
    check_y(y, "csr_avx512_omp");
    for (const int C : {8, 16, 32}) {
      const auto S = spmv_opt::build_sell_c(A, C);
      std::fill(y.begin(), y.end(), 0.0);
      spmv_opt::sell_c_spmv(S, x.data(), y.data(), 3);
      check_y(y, "SELL-C random C=" + std::to_string(C));
    }
  }
}

} // namespace

int main() {
  test_tiny();
  test_random();
  if (failures == 0) {
    std::cout << "ALL TESTS PASSED (" << (spmv_opt::avx512_compiled() ? "AVX-512" : "scalar only") << ")\n";
    return 0;
  }
  std::cout << failures << " FAILURE(S)\n";
  return 1;
}
