// SPDX-License-Identifier: BSD-3-Clause
// SPDX-FileCopyrightText: 2026 Drizel-zhui
//
// Reproducible single-machine SpMV benchmark for the course project.
//
// Usage:
//   spmv_bench <matrix.csr> --out result.csv [--reps 10] [--warmup 3]
//              [--threads 16] [--kernels all]
//
// The CSV has one row per kernel. Times are wall-clock steady_clock seconds
// and statistics are over `reps` measured launches after `warmup` launches.
#include "spmv_opt/spmv.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

using Clock = std::chrono::steady_clock;
using spmv_opt::CsrMatrix;
using spmv_opt::SellCMatrix;

namespace {

struct Options {
  std::string matrix;
  std::string out;
  std::string kernels = "all";
  int reps = 10;
  int warmup = 3;
  int threads = 0;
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
    else if (a == "--threads") o.threads = std::stoi(next());
    else if (a == "--kernels") o.kernels = next();
  }
  if (o.matrix.empty()) throw std::runtime_error("missing matrix path");
  if (o.out.empty()) o.out = "spmv_results.csv";
  if (o.reps <= 0 || o.warmup < 0 || o.threads < 0) throw std::runtime_error("bad numeric option");
  return o;
}

bool want(const Options &o, const std::string &name) {
  if (o.kernels == "all") return true;
  std::stringstream ss(o.kernels);
  std::string item;
  while (std::getline(ss, item, ',')) if (item == name) return true;
  return false;
}

std::string csv_quote(const std::string &s) {
  std::string r = "\"";
  for (char c : s) { if (c == '"') r += '"'; r += c; }
  return r + "\"";
}

void run_case(std::ofstream &out, const Options &o, const CsrMatrix &A,
              const std::string &name, int threads, std::vector<double> &y,
              const std::function<void()> &launch, const std::vector<double> &y_ref,
              double compulsory_bytes) {
  // `launch` writes through the y buffer provided by the caller; validate
  // correctness of that same buffer after warmup/timed launches.
  for (int w = 0; w < o.warmup; ++w) launch();
  std::vector<double> times;
  times.reserve(static_cast<std::size_t>(o.reps));
  for (int r = 0; r < o.reps; ++r) {
    const auto t0 = Clock::now();
    launch();
    const auto t1 = Clock::now();
    times.push_back(std::chrono::duration<double>(t1 - t0).count());
  }
  std::sort(times.begin(), times.end());
  const double median = times[times.size() / 2];
  const double min_t = times.front();
  const double max_t = times.back();

  // `launch` writes through capture `y`; report errors from the last run.
  double num = 0.0, den = 0.0, max_abs = 0.0, max_rel = 0.0;
  for (std::int32_t i = 0; i < A.nrows; ++i) {
    const double d = y[static_cast<std::size_t>(i)] - y_ref[static_cast<std::size_t>(i)];
    num += d * d;
    den += y_ref[static_cast<std::size_t>(i)] * y_ref[static_cast<std::size_t>(i)];
    max_abs = std::max(max_abs, std::abs(d));
    max_rel = std::max(max_rel, std::abs(d) / (1.0 + std::abs(y_ref[static_cast<std::size_t>(i)])));
  }
  const double rel_l2 = std::sqrt(num / std::max(den, 1e-300));
  const double gflops = 2.0 * static_cast<double>(A.nnz) / median / 1e9;
  const double gbps = compulsory_bytes / median / 1e9;
  out << csv_quote(o.matrix) << ',' << A.nrows << ',' << A.ncols << ',' << A.nnz << ','
      << csv_quote(name) << ',' << threads << ',' << o.reps << ','
      << std::setprecision(10) << median << ',' << min_t << ',' << max_t << ','
      << gflops << ',' << gbps << ',' << rel_l2 << ',' << max_rel << '\n';
  std::cout << std::left << std::setw(28) << name << " threads=" << std::setw(3) << threads
            << " median=" << std::setw(12) << std::setprecision(6) << median
            << " s  " << std::setw(10) << gflops << " GFLOP/s  " << std::setw(9) << gbps
            << " GB/s  relL2=" << rel_l2 << '\n';
}

} // namespace

int main(int argc, char **argv) {
  try {
    const Options o = parse_args(argc, argv);
    const CsrMatrix A = spmv_opt::load_csr_binary(o.matrix);
    int threads = o.threads;
    if (threads <= 0) {
#ifdef _OPENMP
      threads = omp_get_max_threads();
#else
      threads = 1;
#endif
    }
    std::cout << "matrix=" << o.matrix << " nrows=" << A.nrows << " ncols=" << A.ncols
              << " nnz=" << A.nnz << " threads=" << threads << " reps=" << o.reps
              << " warmup=" << o.warmup << "\n";
    std::vector<double> x(static_cast<std::size_t>(A.ncols));
    for (std::int32_t i = 0; i < A.ncols; ++i)
      x[static_cast<std::size_t>(i)] = std::sin(0.001 * static_cast<double>(i)) + 1.25;
    std::vector<double> y_ref(static_cast<std::size_t>(A.nrows), 0.0);
    spmv_opt::csr_spmv_scalar(A, x.data(), y_ref.data());
    const double bytes = spmv_opt::compulsory_bytes(A);

    std::ofstream out(o.out, std::ios::binary);
    if (!out) throw std::runtime_error("cannot open " + o.out);
    out << "matrix,nrows,ncols,nnz,kernel,threads,reps,median_s,min_s,max_s,"
           "gflops,gbps_compulsory,rel_l2,max_rel_err\n";
    out << std::setprecision(10);

    if (want(o, "csr_scalar")) {
      std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
      run_case(out, o, A, "csr_scalar", 1, y,
               [&]() { spmv_opt::csr_spmv_scalar(A, x.data(), y.data()); }, y_ref, bytes);
    }
    if (want(o, "csr_scalar_omp_static")) {
      std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
      run_case(out, o, A, "csr_scalar_omp_static", threads, y,
               [&]() { spmv_opt::csr_spmv_scalar_omp(A, x.data(), y.data(), threads, false); },
               y_ref, bytes);
    }
    if (want(o, "csr_scalar_omp_dynamic")) {
      std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
      run_case(out, o, A, "csr_scalar_omp_dynamic", threads, y,
               [&]() { spmv_opt::csr_spmv_scalar_omp(A, x.data(), y.data(), threads, true); },
               y_ref, bytes);
    }
    if (spmv_opt::avx512_compiled()) {
      if (want(o, "csr_avx512")) {
        std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
        run_case(out, o, A, "csr_avx512", 1, y,
                 [&]() { spmv_opt::csr_spmv_avx512(A, x.data(), y.data()); }, y_ref, bytes);
      }
      if (want(o, "csr_avx512_omp_static")) {
        std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
        run_case(out, o, A, "csr_avx512_omp_static", threads, y,
                 [&]() { spmv_opt::csr_spmv_avx512_omp(A, x.data(), y.data(), threads, false); },
                 y_ref, bytes);
      }
      if (want(o, "csr_avx512_omp_dynamic")) {
        std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
        run_case(out, o, A, "csr_avx512_omp_dynamic", threads, y,
                 [&]() { spmv_opt::csr_spmv_avx512_omp(A, x.data(), y.data(), threads, true); },
                 y_ref, bytes);
      }
      const std::vector<int> CS = {8, 16, 32};
      for (int C : CS) {
        const std::string name = "sell_c" + std::to_string(C) + "_omp";
        if (!want(o, name) && !want(o, "sell")) continue;
        const auto tb0 = Clock::now();
        const SellCMatrix S = spmv_opt::build_sell_c(A, C);
        const auto tb1 = Clock::now();
        const double build_ms = std::chrono::duration<double, std::milli>(tb1 - tb0).count();
        std::cout << "  built " << name << " chunks=" << S.chunks.size()
                  << " padded_nnz=" << S.values.size() << " build_ms=" << build_ms << '\n';
        std::vector<double> y(static_cast<std::size_t>(A.nrows), 0.0);
        run_case(out, o, A, name, threads, y,
                 [&]() { spmv_opt::sell_c_spmv(S, x.data(), y.data(), threads); }, y_ref, bytes);
      }
    } else {
      std::cout << "AVX-512 kernels were not compiled in; skipping them.\n";
    }
    out.close();
    std::cout << "wrote " << o.out << "\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
