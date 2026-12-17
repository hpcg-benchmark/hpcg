//@HEADER
// ***************************************************
//
// HPCG course project: STREAM-style memory bandwidth microbenchmark
//
// Measures achievable DRAM bandwidth on this machine so the roofline
// ceiling is measured, not only analytic (E19).  Kernels follow STREAM:
//   copy  c[i] = a[i]                 16 B/element
//   scale b[i] = q * c[i]             16 B/element
//   add   c[i] = a[i] + b[i]          24 B/element
//   triad a[i] = b[i] + q * c[i]      24 B/element
// Working set per array: 32M doubles = 256 MB >> L3 (24 MB), so all
// traffic is DRAM.  Timing: 2 warmup + --reps timed, report best and
// median rate (STREAM convention: best rate).  A checksum is printed so
// the compiler cannot eliminate the loops.
//
// Usage: bw_bench.exe [--threads 1,24] [--reps 10] [--csv out.csv]
// Build: same flags as the project opt build (/O2 /arch:AVX2 /openmp).
// ***************************************************
//@HEADER

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <omp.h>

static const long N = 32L * 1024 * 1024;   // 256 MB per array
static const double Q = 3.0;

int main(int argc, char ** argv) {
  int reps = 10;
  const char * csv = 0;
  std::string tl = "1,24";
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--reps") && i + 1 < argc) reps = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--csv") && i + 1 < argc) csv = argv[++i];
    else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) tl = argv[++i];
  }
  std::vector<double> a(N), b(N), c(N);
#pragma omp parallel for schedule(static)
  for (long i = 0; i < N; ++i) { a[i] = 1.0; b[i] = 2.0; c[i] = 0.0; }

  FILE * cf = 0;
  if (csv) {
    cf = std::fopen(csv, "a");
    if (cf && std::ftell(cf) == 0)
      std::fprintf(cf, "threads,kernel,elems,reps,best_gbps,med_gbps,checksum\n");
  }
  size_t pos = 0;
  while (pos < tl.size()) {
    size_t comma = tl.find(',', pos);
    int th = std::atoi(tl.substr(pos, comma == std::string::npos ? comma : comma - pos).c_str());
    pos = comma == std::string::npos ? tl.size() : comma + 1;
    omp_set_num_threads(th);
    const char * kernels[4] = { "copy", "scale", "add", "triad" };
    const double bytes[4] = { 16.0, 16.0, 24.0, 24.0 };
    for (int k = 0; k < 4; ++k) {
      for (int w = 0; w < 2; ++w) {
#pragma omp parallel for schedule(static)
        for (long i = 0; i < N; ++i) {
          if (k == 0) c[i] = a[i];
          else if (k == 1) b[i] = Q * c[i];
          else if (k == 2) c[i] = a[i] + b[i];
          else a[i] = b[i] + Q * c[i];
        }
      }
      std::vector<double> ts;
      for (int r = 0; r < reps; ++r) {
        const double t0 = omp_get_wtime();
#pragma omp parallel for schedule(static)
        for (long i = 0; i < N; ++i) {
          if (k == 0) c[i] = a[i];
          else if (k == 1) b[i] = Q * c[i];
          else if (k == 2) c[i] = a[i] + b[i];
          else a[i] = b[i] + Q * c[i];
        }
        ts.push_back(omp_get_wtime() - t0);
      }
      std::sort(ts.begin(), ts.end());
      const double best = double(N) * bytes[k] / ts.front() / 1e9;
      const double med = double(N) * bytes[k] / ts[ts.size() / 2] / 1e9;
      double sum = 0.0;
      for (long i = 0; i < N; i += 997) sum += a[i] + b[i] + c[i];
      std::printf("%d,%s,%ld,%d,%.2f,%.2f,%.6f\n", th, kernels[k], N, reps, best, med, sum);
      if (cf) { std::fprintf(cf, "%d,%s,%ld,%d,%.2f,%.2f,%.6f\n", th, kernels[k], N, reps, best, med, sum); std::fflush(cf); }
    }
  }
  if (cf) std::fclose(cf);
  return 0;
}