// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// Optional CPU external baseline: Intel oneMKL inspector/expert CSR SpMV.
// Build example (the wheel paths are environment-specific):
//   g++ -O3 -march=native -fopenmp -std=c++17 -I spmv_opt/include \
//       -I <venv>/include spmv_opt/bench/bench_mkl.cpp \
//       build_spmv/libspmv_opt.a <venv>/lib/libmkl_rt.so.3 \
//       -Wl,-rpath,<venv>/lib -o build_spmv/spmv_bench_mkl
#include "spmv_opt/spmv.hpp"

#include <mkl.h>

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

static void mkl_check(sparse_status_t s) {
  if (s != SPARSE_STATUS_SUCCESS) {
    throw std::runtime_error("MKL sparse status " + std::to_string(static_cast<int>(s)));
  }
}

int main(int argc, char **argv) {
  try {
    std::string matrix, out = "mkl_results.csv";
    int reps = 10, warmup = 3, threads = 40;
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
      else if (a == "--threads") threads = std::stoi(next());
      else if (a == "--matrix") matrix = next();
    }
    if (matrix.empty()) throw std::runtime_error("usage: spmv_bench_mkl matrix.csr --out file.csv --threads 40");
    mkl_set_num_threads(threads);
    const spmv_opt::CsrMatrix A = spmv_opt::load_csr_binary(matrix);
    std::vector<double> x(static_cast<std::size_t>(A.ncols));
    for (std::int32_t i = 0; i < A.ncols; ++i)
      x[static_cast<std::size_t>(i)] = std::sin(0.001 * static_cast<double>(i)) + 1.25;
    std::vector<double> y_ref(static_cast<std::size_t>(A.nrows), 0.0), y(static_cast<std::size_t>(A.nrows), 0.0);
    spmv_opt::csr_spmv_scalar(A, x.data(), y_ref.data());

    // mkl_sparse_d_create_csr wants MKL_INT row pointers; the benchmark CSR has int64 row_ptr.
    std::vector<MKL_INT> row_ptr32(A.row_ptr.size());
    for (std::size_t i = 0; i < A.row_ptr.size(); ++i) row_ptr32[i] = static_cast<MKL_INT>(A.row_ptr[i]);
    sparse_matrix_t m = nullptr;
    matrix_descr descr{};
    descr.type = SPARSE_MATRIX_TYPE_GENERAL;
    descr.mode = SPARSE_FILL_MODE_FULL;
    descr.diag = SPARSE_DIAG_NON_UNIT;
    mkl_check(mkl_sparse_d_create_csr(&m, SPARSE_INDEX_BASE_ZERO, A.nrows, A.ncols,
                                      row_ptr32.data(), row_ptr32.data() + 1,
                                      reinterpret_cast<MKL_INT *>(const_cast<std::int32_t *>(A.col_idx.data())),
                                      const_cast<double *>(A.values.data())));
    // Let oneMKL choose its own internal optimization (the documented default path).
    mkl_check(mkl_sparse_set_mv_hint(m, SPARSE_OPERATION_NON_TRANSPOSE, descr, 1000));
    mkl_check(mkl_sparse_optimize(m));
    auto launch = [&]() {
      mkl_check(mkl_sparse_d_mv(SPARSE_OPERATION_NON_TRANSPOSE, 1.0, m, descr, x.data(), 0.0, y.data()));
    };
    for (int w = 0; w < warmup; ++w) launch();
    std::vector<double> times;
    times.reserve(static_cast<std::size_t>(reps));
    for (int r = 0; r < reps; ++r) {
      const auto t0 = std::chrono::steady_clock::now();
      launch();
      const auto t1 = std::chrono::steady_clock::now();
      times.push_back(std::chrono::duration<double>(t1 - t0).count());
    }
    std::sort(times.begin(), times.end());
    const double med = times[times.size() / 2];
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
    f << "matrix,nrows,ncols,nnz,kernel,threads,reps,median_s,min_s,max_s,gflops,gbps_compulsory,rel_l2,max_rel_err\n";
    f << std::setprecision(10) << '"' << matrix << "\"," << A.nrows << ',' << A.ncols << ',' << A.nnz
      << ",mkl_sparse_d_mv," << threads << ',' << reps << ',' << med << ','
      << times.front() << ',' << times.back() << ',' << 2.0 * A.nnz / med / 1e9 << ','
      << bytes / med / 1e9 << ',' << rel_l2 << ',' << max_rel << '\n';
    char version[1024] = {0};
    mkl_get_version_string(version, sizeof(version));
    std::cout << "mkl_sparse_d_mv median=" << med << " s  " << 2.0 * A.nnz / med / 1e9
              << " GFLOP/s  relL2=" << rel_l2 << "  version=" << version << '\n';
    mkl_sparse_destroy(m);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
