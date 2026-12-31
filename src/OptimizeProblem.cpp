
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
 @file OptimizeProblem.cpp

 HPCG routine
 */

#include "OptimizeProblem.hpp"
#if defined(HPCG_SPMV_VARIANT) && (HPCG_SPMV_VARIANT >= 1)
#include "SpMV_CSR.hpp"
#include <cassert>
#include <cstdio>
#ifdef _OPENMP
#include <omp.h>
#endif
#endif
/*!
  Optimizes the data structures used for CG iteration to increase the
  performance of the benchmark version of the preconditioned CG algorithm.

  @param[inout] A      The known system matrix, also contains the MG hierarchy in attributes Ac and mgData.
  @param[inout] data   The data structure with all necessary CG vectors preallocated
  @param[inout] b      The known right hand side vector
  @param[inout] x      The solution vector to be computed in future CG iteration
  @param[inout] xexact The exact solution vector

  @return returns 0 upon success and non-zero otherwise

  @see GenerateGeometry
  @see GenerateProblem
*/
int OptimizeProblem(SparseMatrix & A, CGData & data, Vector & b, Vector & x, Vector & xexact) {

#if defined(HPCG_SPMV_VARIANT) && (HPCG_SPMV_VARIANT >= 1)
  (void)data;
  (void)b;
  (void)x;
  (void)xexact;

  if (A.optimizationData != 0) {
    spmv_csr::destroy_csr(static_cast<spmv_csr::CSRMatrix *>(A.optimizationData));
    A.optimizationData = 0;
  }

#if HPCG_SPMV_VARIANT >= 3
  bool pin_policy_valid = true;
  const spmv_csr::PinPolicy pin_policy =
      spmv_csr::parse_pin_policy_env(spmv_csr::PinPolicy::None, &pin_policy_valid);
  if (!pin_policy_valid) {
    std::fprintf(stderr,
        "WARNING: Invalid SPMV_PIN_POLICY value (expected none|pcore_phys|pcore_smt|compact); "
        "falling back to 'none'.\n");
  } else if (pin_policy != spmv_csr::PinPolicy::None) {
    const int pinned = spmv_csr::pin_omp_threads(pin_policy);
    if (pinned < 0) {
      std::fprintf(stderr,
          "WARNING: spmv_csr::pin_omp_threads(%s) failed; continuing with OS default thread affinity.\n",
          spmv_csr::pin_policy_name(pin_policy));
    }
  }
  const bool parallel_build = true;
#else
  const bool parallel_build = false;
#endif

  spmv_csr::CSRMatrix * csr = spmv_csr::build_csr_from_row_pointers(
      static_cast<int64_t>(A.localNumberOfRows),
      static_cast<int64_t>(A.localNumberOfColumns),
      A.nonzerosInRow,
      A.mtxIndL,
      A.matrixValues,
      A.matrixDiagonal,
      parallel_build);
  if (!csr) {
    return 1;
  }
  assert(csr->nnz == static_cast<int64_t>(A.localNumberOfNonzeros));

#if HPCG_SPMV_VARIANT == 4
#ifdef _OPENMP
  const int64_t max_threads =
      (std::max)(static_cast<int64_t>(1), static_cast<int64_t>(omp_get_max_threads()));
#else
  const int64_t max_threads = 1;
#endif
  if (!spmv_csr::prepare_nnz_splits(csr, max_threads * 8)) {
    spmv_csr::destroy_csr(csr);
    return 1;
  }
#endif

  A.optimizationData = csr;
  return 0;
#else
  // This function can be used to completely transform any part of the data structures.
  // Right now it does nothing, so compiling with a check for unused variables results in complaints

#if defined(HPCG_USE_MULTICOLORING)
  const local_int_t nrow = A.localNumberOfRows;
  std::vector<local_int_t> colors(nrow, nrow); // value `nrow' means `uninitialized'; initialized colors go from 0 to nrow-1
  int totalColors = 1;
  colors[0] = 0; // first point gets color 0

  // Finds colors in a greedy (a likely non-optimal) fashion.

  for (local_int_t i=1; i < nrow; ++i) {
    if (colors[i] == nrow) { // if color not assigned
      std::vector<int> assigned(totalColors, 0);
      int currentlyAssigned = 0;
      const local_int_t * const currentColIndices = A.mtxIndL[i];
      const int currentNumberOfNonzeros = A.nonzerosInRow[i];

      for (int j=0; j< currentNumberOfNonzeros; j++) { // scan neighbors
        local_int_t curCol = currentColIndices[j];
        if (curCol < i) { // if this point has an assigned color (points beyond `i' are unassigned)
          if (assigned[colors[curCol]] == 0)
            currentlyAssigned += 1;
          assigned[colors[curCol]] = 1; // this color has been used before by `curCol' point
        } // else // could take advantage of indices being sorted
      }

      if (currentlyAssigned < totalColors) { // if there is at least one color left to use
        for (int j=0; j < totalColors; ++j)  // try all current colors
          if (assigned[j] == 0) { // if no neighbor with this color
            colors[i] = j;
            break;
          }
      } else {
        if (colors[i] == nrow) {
          colors[i] = totalColors;
          totalColors += 1;
        }
      }
    }
  }

  std::vector<local_int_t> counters(totalColors);
  for (local_int_t i=0; i<nrow; ++i)
    counters[colors[i]]++;

  // form in-place prefix scan
  local_int_t old=counters[0], old0;
  for (local_int_t i=1; i < totalColors; ++i) {
    old0 = counters[i];
    counters[i] = counters[i-1] + old;
    old = old0;
  }
  counters[0] = 0;

  // translate `colors' into a permutation
  for (local_int_t i=0; i<nrow; ++i) // for each color `c'
    colors[i] = counters[colors[i]]++;
#endif

  return 0;
#endif // HPCG_SPMV_VARIANT >= 1
}

// Helper function (see OptimizeProblem.hpp for details)
double OptimizeProblemMemoryUse(const SparseMatrix & A) {

#if defined(HPCG_SPMV_VARIANT) && (HPCG_SPMV_VARIANT >= 1)
  return spmv_csr::memory_use_bytes(
      static_cast<const spmv_csr::CSRMatrix *>(A.optimizationData));
#else
  return 0.0;
#endif

}
