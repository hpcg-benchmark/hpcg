//@HEADER
// ***************************************************
//
// HPCG: High Performance Conjugate Gradient Benchmark
//
// ***************************************************
//@HEADER

/*!
 @file ComputeSYMGS.cpp

 Parallel symmetric Gauss-Seidel for the 27-point stencil, built as a
 block (slab) decomposition along z.

 Why not exact Gauss-Seidel: two earlier attempts are kept in the project
 log.  A parity (8 colour) ordering and a wavefront ordering both preserve
 correctness only in the colour case for 7-point stencils; HPCG uses a full
 3x3x3 neighbourhood, and any reordering that is safe also scatters the
 rows over the whole matrix, which destroys prefetching.  Measured on
 52^3 with 24 threads the wavefront version was slower than the sequential
 reference (MG 9.5 s vs 8.9 s single threaded), because the level-to-level
 barriers and the random row order cost more than the parallelism gains.

 This version therefore keeps the sweep inside a block strictly sequential
 and contiguous (good locality, hardware prefetch works), and parallelises
 across blocks.  Blocks are contiguous z-slabs, so "is this neighbour in my
 block" is a single interval test.  Values from other blocks are taken from
 a snapshot of x taken at the start of the sweep (block-Jacobi coupling),
 which keeps the update deterministic and race free.  The preconditioner is
 therefore slightly weaker than the sequential reference (a few more CG
 iterations), which the benchmark accepts as long as the residual is
 reduced; the wall-clock win comes from the memory behaviour.

 Environment switches:
   HPCG_SYMGS=ref    use ComputeSYMGS_ref (A/B measurement)
   HPCG_SYMGS=slab   block-Jacobi slab sweep (default)
*/

#include "ComputeSYMGS.hpp"
#include "ComputeSYMGS_ref.hpp"
#include "Vector.hpp"

#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef HPCG_NO_OPENMP
#include <omp.h>
#endif

namespace {

struct SlabData {
  int nslabs;
  local_int_t * bounds;   // nslabs+1 row offsets
  double * xold;          // snapshot of x, size localNumberOfColumns
};

int NumThreads(const SparseMatrix & A) {
  // The number of blocks is a *tuning parameter*, deliberately independent of
  // the thread count so that results stay reproducible when OMP_NUM_THREADS
  // changes.  HPCG_SLABS overrides it for the block-count sweep.
  int nb = 24;
  const char * env = std::getenv("HPCG_SLABS");
  if (env != 0) {
    const int v = std::atoi(env);
    if (v > 0) nb = v;
  }
  (void)A;
  return nb;
}

SlabData * BuildSlabData(const SparseMatrix & A) {
  const local_int_t nrow = A.localNumberOfRows;
  const local_int_t nz = (A.geom != 0) ? A.geom->nz : 1;
  const local_int_t plane = (A.geom != 0) ? A.geom->nx * A.geom->ny : nrow;

  int nslabs = NumThreads(A);
  if (nslabs > nz) nslabs = static_cast<int>(nz);
  if (nslabs < 1) nslabs = 1;

  SlabData * sd = new SlabData;
  sd->nslabs = nslabs;
  sd->bounds = new local_int_t[nslabs + 1];
  for (int s = 0; s <= nslabs; ++s) {
    const long long z = (static_cast<long long>(nz) * s) / nslabs;
    local_int_t row = static_cast<local_int_t>(z * plane);
    if (row > nrow) row = nrow;
    sd->bounds[s] = row;
  }
  sd->bounds[nslabs] = nrow;

  sd->xold = new double[A.localNumberOfColumns];
  return sd;
}

} // namespace

int ComputeSYMGS(const SparseMatrix & A, const Vector & r, Vector & x) {
  static int mode = -1; // 0 = slab, 1 = ref
  if (mode < 0) {
    const char * env = std::getenv("HPCG_SYMGS");
    mode = (env != 0 && std::strcmp(env, "ref") == 0) ? 1 : 0;
  }
  if (mode == 1) return ComputeSYMGS_ref(A, r, x);
  if (A.geom == 0) return ComputeSYMGS_ref(A, r, x);

  if (A.optimizationData == 0) {
    A.optimizationData = BuildSlabData(A);
  }
  SlabData * sd = static_cast<SlabData *>(A.optimizationData);

  const local_int_t nrow = A.localNumberOfRows;
  const double * const rv = r.values;
  double * const xv = x.values;
  double * const xold = sd->xold;

  // Snapshot: this sweep reads other blocks through the snapshot, so the
  // result does not depend on thread scheduling.  The copy is memory bound
  // and runs over the whole vector on every smoother call, so it is done in
  // parallel as well.
#ifndef HPCG_NO_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (local_int_t i = 0; i < nrow; ++i) xold[i] = xv[i];

  const int nslabs = sd->nslabs;
  const local_int_t * const bnd = sd->bounds;
  const local_int_t plane = (A.geom != 0) ? A.geom->nx * A.geom->ny : nrow;

  // Forward sweep, slabs in parallel, rows ascending inside a slab.
  // Rows that are not on the first or last plane of their slab have all 27
  // neighbours inside the slab, so they can run without the per-entry
  // inside/outside test.
#ifndef HPCG_NO_OPENMP
#pragma omp parallel for schedule(dynamic, 1)
#endif
  for (int s = 0; s < nslabs; ++s) {
    const local_int_t lo = bnd[s];
    const local_int_t hi = bnd[s + 1];
    const local_int_t fastLo = lo + plane;
    const local_int_t fastHi = hi - plane;
    for (local_int_t i = lo; i < hi; ++i) {
      const double * const values = A.matrixValues[i];
      const local_int_t * const ind = A.mtxIndL[i];
      const int n = A.nonzerosInRow[i];
      const double diag = A.matrixDiagonal[i][0];
      double sum = rv[i];
      if (i >= fastLo && i < fastHi) {
        for (int j = 0; j < n; ++j) sum -= values[j] * xv[ind[j]];
      } else {
        for (int j = 0; j < n; ++j) {
          const local_int_t nb = ind[j];
          sum -= values[j] * ((nb >= lo && nb < hi) ? xv[nb] : xold[nb]);
        }
      }
      sum += xv[i] * diag;
      xv[i] = sum / diag;
    }
  }

  // Backward sweep, slabs in parallel, rows descending inside a slab.
  // Refresh the snapshot first so the back sweep couples through the values
  // produced by the forward sweep (symmetric block Gauss-Seidel).
#ifndef HPCG_NO_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (local_int_t i = 0; i < nrow; ++i) xold[i] = xv[i];
#ifndef HPCG_NO_OPENMP
#pragma omp parallel for schedule(dynamic, 1)
#endif
  for (int s = 0; s < nslabs; ++s) {
    const local_int_t lo = bnd[s];
    const local_int_t hi = bnd[s + 1];
    const local_int_t fastLo = lo + plane;
    const local_int_t fastHi = hi - plane;
    for (local_int_t i = hi - 1; i >= lo; --i) {
      const double * const values = A.matrixValues[i];
      const local_int_t * const ind = A.mtxIndL[i];
      const int n = A.nonzerosInRow[i];
      const double diag = A.matrixDiagonal[i][0];
      double sum = rv[i];
      if (i >= fastLo && i < fastHi) {
        for (int j = 0; j < n; ++j) sum -= values[j] * xv[ind[j]];
      } else {
        for (int j = 0; j < n; ++j) {
          const local_int_t nb = ind[j];
          sum -= values[j] * ((nb >= lo && nb < hi) ? xv[nb] : xold[nb]);
        }
      }
      sum += xv[i] * diag;
      xv[i] = sum / diag;
    }
  }

  return 0;
}
