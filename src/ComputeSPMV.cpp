
//@HEADER
// ***************************************************
//
// HPCG: High Performance Conjugate Gradient Benchmark
//
// Contact:
// Michael A. Heroux ( maherou@sandia.gov)
// Jack Dongarra     (dongarra@eecs.utk.edu)
// Piotr Luszczek    (luszczek@eecs.utk.edu)
//
// ***************************************************
//@HEADER

/*!
 @file ComputeSPMV.cpp

 HPCG routine
 */

#include "ComputeSPMV.hpp"
#include "ComputeSPMV_ref.hpp"
#include <cassert>

#ifndef HPCG_NO_MPI
#include "ExchangeHalo.hpp"
#endif

#if defined(HPCG_SPMV_VARIANT) && (HPCG_SPMV_VARIANT >= 1)
#include "SpMV_CSR.hpp"
#endif

/*!
  Routine to compute sparse matrix vector product y = Ax where:
  Precondition: First call exchange_externals to get off-processor values of x

  This routine calls the reference SpMV implementation by default, but
  can be replaced by a custom, optimized routine suited for
  the target system.

  @param[in]  A the known system matrix
  @param[in]  x the known vector
  @param[out] y the On exit contains the result: Ax.

  @return returns 0 upon success and non-zero otherwise

  @see ComputeSPMV_ref
*/
int ComputeSPMV( const SparseMatrix & A, Vector & x, Vector & y) {

#if defined(HPCG_SPMV_VARIANT) && (HPCG_SPMV_VARIANT >= 1)
  assert(x.localLength >= A.localNumberOfColumns);
  assert(y.localLength >= A.localNumberOfRows);

  const spmv_csr::CSRMatrix * csr =
      static_cast<const spmv_csr::CSRMatrix *>(A.optimizationData);
  if (csr == 0) {
    A.isSpmvOptimized = false;
    return ComputeSPMV_ref(A, x, y);
  }

#ifndef HPCG_NO_MPI
  ExchangeHalo(A, x);
#endif

  A.isSpmvOptimized = true;

#if HPCG_SPMV_VARIANT == 1
  spmv_csr::spmv_csr_scalar(*csr, x.values, y.values);
  return 0;
#elif HPCG_SPMV_VARIANT == 2
  spmv_csr::spmv_csr_avx2(*csr, x.values, y.values);
  return 0;
#elif HPCG_SPMV_VARIANT == 3
  spmv_csr::spmv_csr_avx2_omp_static(*csr, x.values, y.values);
  return 0;
#elif HPCG_SPMV_VARIANT == 4
  spmv_csr::spmv_csr_avx2_omp_nnz_dynamic(*csr, x.values, y.values, 8);
  return 0;
#else
#error "Unsupported HPCG_SPMV_VARIANT value (expected 1, 2, 3, or 4)."
#endif

#else
  // This line and the next two lines should be removed and your version of ComputeSPMV should be used.
  A.isSpmvOptimized = false;
  return ComputeSPMV_ref(A, x, y);
#endif
}
