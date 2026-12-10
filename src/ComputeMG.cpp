//@HEADER
// ***************************************************
//
// HPCG: High Performance Conjugate Gradient Benchmark
//
// ***************************************************
//@HEADER

/*!
 @file ComputeMG.cpp

 Multigrid V-cycle built on the HPCG kernel hooks.  The reference
 implementation (ComputeMG_ref) calls the *_ref kernels directly, which
 bypasses ComputeSYMGS/ComputeSPMV and makes any optimized kernel
 invisible to the multigrid phase.  This version calls the hooks so the
 optimized symmetric Gauss-Seidel is used on every level, and recurses
 through ComputeMG itself.

 With HPCG_MG_TIME=1 the accumulated time of the SYMGS, SpMV, restriction
 and prolongation phases is printed at process exit (kernel breakdown used
 for the performance model).
*/

#include "ComputeMG.hpp"
#include "ComputeSYMGS.hpp"
#include "ComputeSPMV.hpp"
#include "ComputeRestriction_ref.hpp"
#include "ComputeProlongation_ref.hpp"
#include "Vector.hpp"
#include "mytimer.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>

namespace {
// Kernel-level accounting of the multigrid V-cycle.  Enabled with
// HPCG_MG_TIME=1; the totals are printed once at process exit.
double g_acc[4] = {0.0, 0.0, 0.0, 0.0};
long g_calls[4] = {0, 0, 0, 0};

struct MgTimeReport {
  ~MgTimeReport() {
    if (std::getenv("HPCG_MG_TIME") != 0) {
      std::fprintf(stderr,
                   "MGPROF symgs=%.3f spmv=%.3f restrict=%.3f prolong=%.3f symgs_calls=%ld spmv_calls=%ld\n",
                   g_acc[0], g_acc[1], g_acc[2], g_acc[3], g_calls[0], g_calls[1]);
    }
  }
} g_mg_time_report;
} // namespace

int ComputeMG(const SparseMatrix & A, const Vector & r, Vector & x) {
  assert(x.localLength == A.localNumberOfColumns);

  ZeroVector(x);

  int ierr = 0;
  if (A.mgData != 0) {
    const int numberOfPresmootherSteps = A.mgData->numberOfPresmootherSteps;
    for (int i = 0; i < numberOfPresmootherSteps; ++i) {
      const double t0 = mytimer();
      ierr += ComputeSYMGS(A, r, x);
      g_acc[0] += mytimer() - t0;
      ++g_calls[0];
    }
    if (ierr != 0) return ierr;

    double t0 = mytimer();
    ierr = ComputeSPMV(A, x, *A.mgData->Axf);
    g_acc[1] += mytimer() - t0;
    ++g_calls[1];
    if (ierr != 0) return ierr;

    t0 = mytimer();
    ierr = ComputeRestriction_ref(A, r);
    g_acc[2] += mytimer() - t0;
    if (ierr != 0) return ierr;

    ierr = ComputeMG(*A.Ac, *A.mgData->rc, *A.mgData->xc);
    if (ierr != 0) return ierr;

    t0 = mytimer();
    ierr = ComputeProlongation_ref(A, x);
    g_acc[3] += mytimer() - t0;
    if (ierr != 0) return ierr;

    const int numberOfPostsmootherSteps = A.mgData->numberOfPostsmootherSteps;
    for (int i = 0; i < numberOfPostsmootherSteps; ++i) {
      const double t1 = mytimer();
      ierr += ComputeSYMGS(A, r, x);
      g_acc[0] += mytimer() - t1;
      ++g_calls[0];
    }
    if (ierr != 0) return ierr;
  } else {
    const double t0 = mytimer();
    ierr = ComputeSYMGS(A, r, x);
    g_acc[0] += mytimer() - t0;
    ++g_calls[0];
    if (ierr != 0) return ierr;
  }

  return 0;
}
