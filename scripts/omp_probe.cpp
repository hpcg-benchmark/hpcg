#include <cstdio>
#include <cstdlib>
#include <omp.h>

int main(int argc, char ** argv) {
  const long n = 400000000L;
  double t0 = omp_get_wtime();
  double sink = 0.0;
#pragma omp parallel for reduction(+ : sink) schedule(static)
  for (long i = 0; i < n; ++i) {
    double x = (double)i * 1.0000001;
    sink += x * x;
  }
  double t1 = omp_get_wtime();
  std::printf("threads=%d time=%.3f sink=%.1f\n", omp_get_max_threads(), t1 - t0, sink);
  return 0;
}
