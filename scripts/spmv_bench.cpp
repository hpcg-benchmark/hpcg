//@HEADER
// ***************************************************
//
// HPCG course project: standalone SpMV microbenchmark
//
// Measures effective bandwidth / GFLOP/s of three SpMV variants on
// arbitrary Matrix Market matrices (SuiteSparse) and on the generated
// HPCG 27-point stencil:
//   ref     pointer-per-row storage + variable-length inner loop
//           (the layout ComputeSPMV_ref uses without HPCG_CONTIGUOUS_ARRAYS)
//   contig  single contiguous CSR block + row pointers (our generic path)
//   contig64 contiguous CSR with every row start padded to 64 B (E20
//           alignment ablation; byte model stays logical for comparability,
//           padding overhead reported on stderr)
//   stencil verified 3x3x3 fast path (HPCG-generated matrices only)
//
// Usage:
//   spmv_bench.exe --mtx file.mtx --name label [--threads 24] [--reps 7]
//                  [--modes ref,contig] [--csv out.csv]
//   spmv_bench.exe --hpcg 104 --name hpcg104 [--modes ref,contig,stencil] ...
//
// Byte model (documented in docs/data-provenance.md): ref/contig stream
// nnz*(8B value + 4B index) + n*16B (x read + y write); the stencil path
// reads no matrix arrays, modelled as n*24B (x + y + one diagonal per row).
// FLOP model: 2*nnz.  Timing: 2 warmup runs, then --reps timed runs,
// report min and median.  Correctness checked against a serial reference.
// ***************************************************
//@HEADER

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <immintrin.h>
#include <omp.h>

struct Entry { int r, c; double v; };
struct CSR {
  int n; long nnz;
  std::vector<int> rowptr, colidx, nnzrow;
  std::vector<double> vals;
};

static bool ReadMM(const char * path, std::vector<Entry> & e, int & n, int & m) {
  FILE * f = std::fopen(path, "rb");
  if (!f) { std::fprintf(stderr, "cannot open %s\n", path); return false; }
  char line[1024];
  if (!std::fgets(line, sizeof line, f)) { std::fclose(f); return false; }
  bool symmetric = std::strstr(line, "symmetric") != 0;
  bool pattern = std::strstr(line, "pattern") != 0;
  while (std::fgets(line, sizeof line, f)) { if (line[0] != '%') break; }
  long nnz;
  if (std::sscanf(line, "%d %d %ld", &n, &m, &nnz) != 3) { std::fclose(f); return false; }
  e.reserve(symmetric ? 2 * nnz : nnz);
  for (long k = 0; k < nnz; ++k) {
    int i, j; double v = 1.0;
    int got = pattern ? std::fscanf(f, "%d %d", &i, &j)
                      : std::fscanf(f, "%d %d %lf", &i, &j, &v);
    if (got < 2) { std::fclose(f); return false; }
    --i; --j;
    e.push_back(Entry{i, j, v});
    if (symmetric && i != j) e.push_back(Entry{j, i, v});
  }
  std::fclose(f);
  return true;
}

static void BuildCSR(std::vector<Entry> & e, int n, CSR & a) {
  std::sort(e.begin(), e.end(), [](const Entry & x, const Entry & y) {
    return x.r != y.r ? x.r < y.r : x.c < y.c;
  });
  a.n = n;
  a.nnz = (long)e.size();
  a.rowptr.assign(n + 1, 0);
  a.colidx.resize(a.nnz);
  a.vals.resize(a.nnz);
  a.nnzrow.assign(n, 0);
  for (size_t k = 0; k < e.size(); ++k) {
    a.colidx[k] = e[k].c;
    a.vals[k] = e[k].v;
    a.rowptr[e[k].r + 1]++;
  }
  for (int i = 0; i < n; ++i) {
    a.nnzrow[i] = a.rowptr[i + 1];
    a.rowptr[i + 1] += a.rowptr[i];
  }
}

static void GenHpcg(int nx, CSR & a) {
  const int plane = nx * nx, n = nx * nx * nx;
  std::vector<Entry> e;
  e.reserve(27L * n);
  for (int iz = 0; iz < nx; ++iz)
    for (int iy = 0; iy < nx; ++iy)
      for (int ix = 0; ix < nx; ++ix) {
        const int i = iz * plane + iy * nx + ix;
        for (int sz = -1; sz <= 1; ++sz)
          for (int sy = -1; sy <= 1; ++sy)
            for (int sx = -1; sx <= 1; ++sx) {
              const int z = iz + sz, y = iy + sy, x = ix + sx;
              if (z < 0 || z >= nx || y < 0 || y >= nx || x < 0 || x >= nx) continue;
              const int j = z * plane + y * nx + x;
              e.push_back(Entry{i, j, (i == j) ? 26.0 : -1.0});
            }
      }
  BuildCSR(e, n, a);
}

static inline double Plane9(const double * p, int nx) {
  return (p[0] + p[1] + p[2]) + (p[nx] + p[nx + 1] + p[nx + 2])
       + (p[2 * nx] + p[2 * nx + 1] + p[2 * nx + 2]);
}

struct PtrRows {
  std::vector<double *> vp;
  std::vector<int *> ip;
};

// Pointer-per-row layout, built once at setup (as HPCG does), not per call.
static void BuildPtrRows(const CSR & a, PtrRows & p) {
  const int n = a.n;
  p.vp.resize(n);
  p.ip.resize(n);
  for (int i = 0; i < n; ++i) {
    const int nn = a.nnzrow[i];
    p.vp[i] = new double[nn];
    p.ip[i] = new int[nn];
    for (int j = 0; j < nn; ++j) {
      p.vp[i][j] = a.vals[a.rowptr[i] + j];
      p.ip[i][j] = a.colidx[a.rowptr[i] + j];
    }
  }
}

static void RunRef(const CSR & a, const PtrRows & p, const double * x, double * y) {
  const int n = a.n;
#pragma omp parallel for schedule(static)
  for (int i = 0; i < n; ++i) {
    const double * v = p.vp[i];
    const int * c = p.ip[i];
    const int nn = a.nnzrow[i];
    double sum = 0.0;
    for (int j = 0; j < nn; ++j) sum += v[j] * x[c[j]];
    y[i] = sum;
  }
}

static void RunContig(const CSR & a, const double * x, double * y) {
  const int n = a.n;
  const int * rp = a.rowptr.data();
  const int * ci = a.colidx.data();
  const double * va = a.vals.data();
#pragma omp parallel for schedule(static)
  for (int i = 0; i < n; ++i) {
    double sum = 0.0;
    for (int j = rp[i]; j < rp[i + 1]; ++j) sum += va[j] * x[ci[j]];
    y[i] = sum;
  }
}

// contig64: contiguous CSR but every row start padded to a 64 B cache-line
// boundary in both the value and the index array (E20 alignment ablation).
// Tests whether the cache-resident negative result of plain contig comes
// from misaligned row starts / rows sharing cache lines.
struct AlignedCSR {
  std::vector<double> vals;
  std::vector<int> cols;
  std::vector<long> voff, coff;
};

static void BuildAligned(const CSR & a, AlignedCSR & z) {
  z.voff.assign(a.n + 1, 0);
  z.coff.assign(a.n + 1, 0);
  long ve = 0, ce = 0;
  for (int i = 0; i < a.n; ++i) {
    z.voff[i] = ve;
    z.coff[i] = ce;
    ve += a.nnzrow[i];
    ve = (ve + 7) & ~7L;      // 64 B = 8 doubles
    ce += a.nnzrow[i];
    ce = (ce + 15) & ~15L;    // 64 B = 16 ints
  }
  z.voff[a.n] = ve;
  z.coff[a.n] = ce;
  z.vals.assign(ve, 0.0);
  z.cols.assign(ce, 0);
  for (int i = 0; i < a.n; ++i) {
    const int nn = a.nnzrow[i];
    for (int j = 0; j < nn; ++j) {
      z.vals[z.voff[i] + j] = a.vals[a.rowptr[i] + j];
      z.cols[z.coff[i] + j] = a.colidx[a.rowptr[i] + j];
    }
  }
  const double logical = double(a.nnz) * 12.0;
  const double padded = double(ve) * 8.0 + double(ce) * 4.0;
  std::fprintf(stderr, "contig64 padding overhead: %.1f%% of logical matrix bytes\n",
               (padded - logical) / logical * 100.0);
}

static void RunContig64(const AlignedCSR & z, const int * nnzrow, const double * x, double * y) {
  const int n = (int)z.voff.size() - 1;
  const double * va = z.vals.data();
  const int * ci = z.cols.data();
#pragma omp parallel for schedule(static)
  for (int i = 0; i < n; ++i) {
    const double * v = va + z.voff[i];
    const int * c = ci + z.coff[i];
    const int nn = nnzrow[i];
    double sum = 0.0;
    for (int j = 0; j < nn; ++j) sum += v[j] * x[c[j]];
    y[i] = sum;
  }
}

static void RunStencil(const CSR & a, int nx, const double * x, double * y) {
  const int plane = nx * nx;
#pragma omp parallel for schedule(static)
  for (int iz = 0; iz < nx; ++iz) {
    const bool zIn = (iz > 0 && iz < nx - 1);
    for (int iy = 0; iy < nx; ++iy) {
      const int row0 = iz * plane + iy * nx;
      if (zIn && iy > 0 && iy < nx - 1) {
        const double * p = x + row0 - plane - nx;
        for (int ix = 1; ix < nx - 1; ++ix, ++p) {
          y[row0 + ix] = 27.0 * p[plane + nx + 1]
            - (Plane9(p, nx) + Plane9(p + plane, nx) + Plane9(p + 2 * plane, nx));
        }
        // boundary columns of this row
        for (int ix = 0; ix < nx; ix += nx - 1) {
          const int i = row0 + ix;
          double sum = 0.0;
          for (int j = a.rowptr[i]; j < a.rowptr[i + 1]; ++j)
            sum += a.vals[j] * x[a.colidx[j]];
          y[i] = sum;
        }
      } else {
        for (int ix = 0; ix < nx; ++ix) {
          const int i = row0 + ix;
          double sum = 0.0;
          for (int j = a.rowptr[i]; j < a.rowptr[i + 1]; ++j)
            sum += a.vals[j] * x[a.colidx[j]];
          y[i] = sum;
        }
      }
    }
  }
}

// stencil_avx: same fast path with the interior row loop written in explicit
// AVX2 intrinsics (4 rows per iteration, 27 unaligned loads each).  E22 test:
// MSVC /Qvec-report:2 shows it does NOT auto-vectorize any hot loop, and the
// scalar stencil already saturates measured DRAM bandwidth, so explicit SIMD
// is expected to be neutral; this mode measures that instead of assuming it.
static void RunStencilAvx(const CSR & a, int nx, const double * x, double * y) {
  const int plane = nx * nx;
#pragma omp parallel for schedule(static)
  for (int iz = 0; iz < nx; ++iz) {
    const bool zIn = (iz > 0 && iz < nx - 1);
    for (int iy = 0; iy < nx; ++iy) {
      const int row0 = iz * plane + iy * nx;
      if (zIn && iy > 0 && iy < nx - 1) {
        int ix = 1;
        for (; ix + 3 < nx - 1; ix += 4) {
          const double * p = x + row0 + ix - 1 - plane - nx;
          __m256d acc = _mm256_setzero_pd();
          for (int sz = 0; sz < 3; ++sz)
            for (int sy = 0; sy < 3; ++sy) {
              const double * q = p + sz * plane + sy * nx;
              acc = _mm256_add_pd(acc, _mm256_loadu_pd(q));
              acc = _mm256_add_pd(acc, _mm256_loadu_pd(q + 1));
              acc = _mm256_add_pd(acc, _mm256_loadu_pd(q + 2));
            }
          const __m256d c = _mm256_loadu_pd(x + row0 + ix);
          const __m256d r = _mm256_sub_pd(_mm256_mul_pd(c, _mm256_set1_pd(27.0)), acc);
          _mm256_storeu_pd(y + row0 + ix, r);
        }
        for (; ix < nx - 1; ++ix) {
          const double * p = x + row0 + ix - 1 - plane - nx;
          y[row0 + ix] = 27.0 * p[plane + nx + 1]
            - (Plane9(p, nx) + Plane9(p + plane, nx) + Plane9(p + 2 * plane, nx));
        }
        for (int bx = 0; bx < nx; bx += nx - 1) {
          const int i = row0 + bx;
          double sum = 0.0;
          for (int j = a.rowptr[i]; j < a.rowptr[i + 1]; ++j)
            sum += a.vals[j] * x[a.colidx[j]];
          y[i] = sum;
        }
      } else {
        for (int ix = 0; ix < nx; ++ix) {
          const int i = row0 + ix;
          double sum = 0.0;
          for (int j = a.rowptr[i]; j < a.rowptr[i + 1]; ++j)
            sum += a.vals[j] * x[a.colidx[j]];
          y[i] = sum;
        }
      }
    }
  }
}

int main(int argc, char ** argv) {
  const char * mtx = 0; const char * name = "mtx"; const char * csv = 0;
  int hpcg = 0, threads = 24, reps = 7;
  std::string modes = "ref,contig";
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--mtx") && i + 1 < argc) mtx = argv[++i];
    else if (!std::strcmp(argv[i], "--hpcg") && i + 1 < argc) hpcg = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
    else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) threads = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--reps") && i + 1 < argc) reps = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--modes") && i + 1 < argc) modes = argv[++i];
    else if (!std::strcmp(argv[i], "--csv") && i + 1 < argc) csv = argv[++i];
  }
  if (!mtx && !hpcg) { std::fprintf(stderr, "need --mtx or --hpcg\n"); return 2; }
  omp_set_num_threads(threads);

  CSR a;
  if (hpcg) GenHpcg(hpcg, a);
  else {
    std::vector<Entry> e; int n = 0, m = 0;
    if (!ReadMM(mtx, e, n, m)) return 2;
    if (n != m) { std::fprintf(stderr, "non-square matrix\n"); return 2; }
    BuildCSR(e, n, a);
  }

  std::vector<double> x(a.n), y(a.n), yref(a.n);
  for (int i = 0; i < a.n; ++i) x[i] = 1.0 + 0.001 * std::sin(i * 0.7);
  for (int i = 0; i < a.n; ++i) {
    double s = 0.0;
    for (int j = a.rowptr[i]; j < a.rowptr[i + 1]; ++j) s += a.vals[j] * x[a.colidx[j]];
    yref[i] = s;
  }

  FILE * cf = 0;
  if (csv) {
    cf = std::fopen(csv, "a");
    if (cf) {
      std::fseek(cf, 0, SEEK_END);
      if (std::ftell(cf) == 0)
        std::fprintf(cf, "name,mode,rows,nnz,avg_nnz,threads,reps,min_ms,med_ms,gflops,gbps,valid\n");
    }
  }

  // Byte model per mode: ref/contig stream the matrix (8B value + 4B index
  // per nonzero) plus x read / y write; the stencil path reads no matrix
  // arrays at all, only x, y and one diagonal per row.
  const double flops = 2.0 * double(a.nnz);
  PtrRows pr;
  if (modes.find("ref") != std::string::npos) BuildPtrRows(a, pr);
  AlignedCSR az;
  if (modes.find("contig64") != std::string::npos) BuildAligned(a, az);
  std::vector<std::string> ml;
  size_t pos = 0;
  while (pos < modes.size()) {
    size_t comma = modes.find(',', pos);
    ml.push_back(modes.substr(pos, comma == std::string::npos ? comma : comma - pos));
    pos = comma == std::string::npos ? modes.size() : comma + 1;
  }
  for (size_t mi = 0; mi < ml.size(); ++mi) {
    const std::string mode = ml[mi];
    if ((mode == "stencil" || mode == "stencil_avx") && !hpcg) { std::fprintf(stderr, "stencil modes need --hpcg\n"); continue; }
    for (int w = 0; w < 2; ++w) {
      if (mode == "ref") RunRef(a, pr, x.data(), y.data());
      else if (mode == "contig") RunContig(a, x.data(), y.data());
      else if (mode == "contig64") RunContig64(az, a.nnzrow.data(), x.data(), y.data());
      else if (mode == "stencil_avx") RunStencilAvx(a, hpcg, x.data(), y.data());
      else RunStencil(a, hpcg, x.data(), y.data());
    }
    double maxerr = 0.0;
    int worst = 0;
    for (int i = 0; i < a.n; ++i) {
      const double d = std::fabs(y[i] - yref[i]);
      const double s = 1.0 + std::fabs(yref[i]);
      if (d / s > maxerr) { maxerr = d / s; worst = i; }
    }
    const int valid = (maxerr < 1e-8) ? 1 : 0;
    std::fprintf(stderr, "%s %s maxerr=%.3e worst=%d y=%.6f yref=%.6f\n",
                 name, mode.c_str(), maxerr, worst, y[worst], yref[worst]);
    std::vector<double> ts;
    for (int r = 0; r < reps; ++r) {
      const double t0 = omp_get_wtime();
      if (mode == "ref") RunRef(a, pr, x.data(), y.data());
      else if (mode == "contig") RunContig(a, x.data(), y.data());
      else if (mode == "contig64") RunContig64(az, a.nnzrow.data(), x.data(), y.data());
      else if (mode == "stencil_avx") RunStencilAvx(a, hpcg, x.data(), y.data());
      else RunStencil(a, hpcg, x.data(), y.data());
      ts.push_back((omp_get_wtime() - t0) * 1000.0);
    }
    std::sort(ts.begin(), ts.end());
    const double mn = ts.front();
    const double md = ts[ts.size() / 2];
    const double bytes = (mode == "stencil" || mode == "stencil_avx")
      ? double(a.n) * 24.0
      : double(a.nnz) * 12.0 + double(a.n) * 16.0;
    const double gf = flops / (md / 1000.0) / 1e9;
    const double gb = bytes / (md / 1000.0) / 1e9;
    std::printf("%s,%s,%d,%ld,%.2f,%d,%d,%.4f,%.4f,%.2f,%.2f,%d\n",
                name, mode.c_str(), a.n, a.nnz, double(a.nnz) / a.n, threads, reps,
                mn, md, gf, gb, valid);
    if (cf) {
      std::fprintf(cf, "%s,%s,%d,%ld,%.2f,%d,%d,%.4f,%.4f,%.2f,%.2f,%d\n",
                   name, mode.c_str(), a.n, a.nnz, double(a.nnz) / a.n, threads, reps,
                   mn, md, gf, gb, valid);
      std::fflush(cf);
    }
  }
  if (cf) std::fclose(cf);
  return 0;
}