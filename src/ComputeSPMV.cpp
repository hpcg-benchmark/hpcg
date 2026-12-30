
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
#ifndef HPCG_NO_MPI
#include "ExchangeHalo.hpp"
#endif

/*!
  Routine to compute sparse matrix vector product y = Ax where:
  Precondition: First call exchange_externals to get off-processor values of x

  This routine uses the compact CSR buffers prepared by OptimizeProblem.

  @param[in]  A the known system matrix
  @param[in]  x the known vector
  @param[out] y the On exit contains the result: Ax.

  @return returns 0 upon success and non-zero otherwise

  @see ComputeSPMV_ref
*/
int ComputeSPMV( const SparseMatrix & A, Vector & x, Vector & y) {

  const SpmvCsr & csr = A.spmvCsr;
  if (csr.rowOffsets.empty()) {
    A.isSpmvOptimized = false;
    return ComputeSPMV_ref(A, x, y);
  }

  assert(x.localLength >= A.localNumberOfColumns);
  assert(y.localLength >= A.localNumberOfRows);
#ifndef HPCG_NO_MPI
  ExchangeHalo(A, x);
#endif
  A.isSpmvOptimized = true;
  const double * const xv = x.values;
  double * const yv = y.values;
  const local_int_t rows = A.localNumberOfRows;
#ifndef HPCG_NO_OPENMP
  #pragma omp parallel for
#endif
  for (local_int_t row = 0; row < rows; ++row) {
    double sum = 0.0;
    for (local_int_t entry = csr.rowOffsets[row]; entry < csr.rowOffsets[row + 1]; ++entry) {
      sum += csr.values[entry] * xv[csr.columnIndices[entry]];
    }
    yv[row] = sum;
  }
  return 0;
}
