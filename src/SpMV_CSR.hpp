#ifndef SPMV_CSR_HPP
#define SPMV_CSR_HPP

/*!
 @file SpMV_CSR.hpp

 Standalone, reusable CSR (Compressed Sparse Row) container and SpMV kernels.
 Designed with zero dependency on HPCG internal headers so the exact same kernels
 can be invoked both by HPCG (src/OptimizeProblem.cpp, src/ComputeSPMV.cpp) and
 by the standalone multi-sparsity microbenchmark (bench/spmv_bench.cpp).

 Index widths follow docs/benchmark_spec.md:
 - row_ptr : int64_t (8 B, avoids 32-bit overflow at high nnz in microbenchmarks)
 - col_idx : int32_t (4 B, matches AVX2 _mm256_i32gather_pd & HPCG local_int_t)
 - values  : double  (8 B, IEEE 754 FP64)
*/

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

#ifdef _WIN32
#include <malloc.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#define SPMV_HAVE_AVX2_FMA 1
#include <immintrin.h>
#else
#define SPMV_HAVE_AVX2_FMA 0
#endif

#if defined(_MSC_VER)
#define SPMV_RESTRICT __restrict
#elif defined(__GNUC__) || defined(__clang__)
#define SPMV_RESTRICT __restrict__
#else
#define SPMV_RESTRICT
#endif

namespace spmv_csr {

static const size_t kCacheLineBytes = 64;

inline void * aligned_alloc_64(size_t bytes) {
  if (bytes == 0) {
    return nullptr;
  }
#ifdef _WIN32
  void * ptr = _aligned_malloc(bytes, kCacheLineBytes);
  if (!ptr) {
    throw std::bad_alloc();
  }
  return ptr;
#else
  void * ptr = nullptr;
  if (posix_memalign(&ptr, kCacheLineBytes, bytes) != 0 || !ptr) {
    throw std::bad_alloc();
  }
  return ptr;
#endif
}

inline void aligned_free_64(void * ptr) {
  if (!ptr) {
    return;
  }
#ifdef _WIN32
  _aligned_free(ptr);
#else
  std::free(ptr);
#endif
}

template <typename T>
inline T * aligned_new_array(size_t count) {
  if (count == 0) {
    return nullptr;
  }
  if (count > (std::numeric_limits<size_t>::max)() / sizeof(T)) {
    throw std::bad_alloc();
  }
  return static_cast<T *>(aligned_alloc_64(count * sizeof(T)));
}

// ============================================================================
// Hybrid-CPU OpenMP Thread Pinning (Win32 API; MinGW libgomp ignores OMP_PLACES)
// ============================================================================

enum class PinPolicy {
  None = 0,               //!< Leave thread affinity untouched (OS default scheduler)
  PCoreFirstPhysical = 1, //!< Primary P-core threads -> E-cores -> P-core SMT siblings
  PCoreFirstSMT = 2,      //!< Primary P-core threads -> P-core SMT siblings -> E-cores
  Compact = 3             //!< Ascending core order (P-core SMT pairs together, then E-cores)
};

inline const char * pin_policy_name(PinPolicy policy) {
  switch (policy) {
    case PinPolicy::None:               return "none";
    case PinPolicy::PCoreFirstPhysical: return "pcore_phys";
    case PinPolicy::PCoreFirstSMT:      return "pcore_smt";
    case PinPolicy::Compact:            return "compact";
    default:                            return "none";
  }
}

namespace detail {

inline bool iequals_ascii(const char * a, const char * b) {
  if (!a || !b) {
    return false;
  }
  while (*a && *b) {
    const unsigned char ca = static_cast<unsigned char>(*a);
    const unsigned char cb = static_cast<unsigned char>(*b);
    if (std::tolower(ca) != std::tolower(cb)) {
      return false;
    }
    ++a;
    ++b;
  }
  return (*a == '\0' && *b == '\0');
}

#if defined(_WIN32) && defined(_OPENMP)
inline std::vector<int> build_pinned_cpu_order(PinPolicy policy) {
  std::vector<int> order;
  if (policy == PinPolicy::None) {
    return order;
  }

  DWORD_PTR proc_mask = 0;
  DWORD_PTR sys_mask = 0;
  if (!GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask) || proc_mask == 0) {
    return order;
  }

  DWORD len = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
  if (len == 0) {
    return order;
  }

  std::vector<unsigned char> buf(len);
  auto * info_base = reinterpret_cast<unsigned char *>(buf.data());
  if (!GetLogicalProcessorInformationEx(
          RelationProcessorCore,
          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(info_base),
          &len)) {
    return order;
  }

  struct CoreInfo {
    uint8_t eff_class;
    std::vector<int> cpus;
  };
  std::vector<CoreInfo> cores;

  const int max_bits = static_cast<int>(sizeof(DWORD_PTR) * 8);
  const DWORD min_proc_record_size = static_cast<DWORD>(
      offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor) +
      sizeof(PROCESSOR_RELATIONSHIP));
  DWORD offset = 0;
  while (offset + sizeof(DWORD) * 2 <= len) {
    auto * entry = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(info_base + offset);
    if (entry->Size < sizeof(DWORD) * 2 || offset + entry->Size > len) {
      break;
    }
    if (entry->Relationship == RelationProcessorCore &&
        entry->Size >= min_proc_record_size &&
        entry->Processor.GroupCount > 0 &&
        entry->Processor.GroupMask[0].Group == 0) {
      const DWORD_PTR allowed =
          static_cast<DWORD_PTR>(entry->Processor.GroupMask[0].Mask) & proc_mask;
      if (allowed != 0) {
        CoreInfo core;
        core.eff_class = static_cast<uint8_t>(entry->Processor.EfficiencyClass);
        for (int b = 0; b < max_bits; ++b) {
          if ((allowed & (static_cast<DWORD_PTR>(1) << b)) != 0) {
            core.cpus.push_back(b);
          }
        }
        if (!core.cpus.empty()) {
          cores.push_back(core);
        }
      }
    }
    offset += entry->Size;
  }

  if (cores.empty()) {
    return order;
  }

  // Sort cores by descending EfficiencyClass (P-cores before E-cores), then ascending CPU ID.
  std::sort(cores.begin(), cores.end(), [](const CoreInfo & a, const CoreInfo & b) {
    if (a.eff_class != b.eff_class) {
      return a.eff_class > b.eff_class;
    }
    return a.cpus[0] < b.cpus[0];
  });

  const uint8_t max_eff = cores[0].eff_class;

  if (policy == PinPolicy::Compact) {
    for (const CoreInfo & core : cores) {
      for (int cpu : core.cpus) {
        order.push_back(cpu);
      }
    }
  } else if (policy == PinPolicy::PCoreFirstPhysical) {
    // 1) Primary thread of each highest-EfficiencyClass (P) core
    for (const CoreInfo & core : cores) {
      if (core.eff_class == max_eff) {
        order.push_back(core.cpus[0]);
      }
    }
    // 2) Primary thread of each lower-EfficiencyClass (E) core
    for (const CoreInfo & core : cores) {
      if (core.eff_class < max_eff) {
        order.push_back(core.cpus[0]);
      }
    }
    // 3) Remaining SMT siblings in descending EfficiencyClass order
    for (const CoreInfo & core : cores) {
      for (size_t s = 1; s < core.cpus.size(); ++s) {
        order.push_back(core.cpus[s]);
      }
    }
  } else if (policy == PinPolicy::PCoreFirstSMT) {
    // 1) Primary thread of each highest-EfficiencyClass (P) core
    for (const CoreInfo & core : cores) {
      if (core.eff_class == max_eff) {
        order.push_back(core.cpus[0]);
      }
    }
    // 2) SMT siblings of highest-EfficiencyClass (P) cores
    for (const CoreInfo & core : cores) {
      if (core.eff_class == max_eff) {
        for (size_t s = 1; s < core.cpus.size(); ++s) {
          order.push_back(core.cpus[s]);
        }
      }
    }
    // 3) Lower-EfficiencyClass (E) cores
    for (const CoreInfo & core : cores) {
      if (core.eff_class < max_eff) {
        for (int cpu : core.cpus) {
          order.push_back(cpu);
        }
      }
    }
  }

  return order;
}
#endif // _WIN32 && _OPENMP

} // namespace detail

inline PinPolicy parse_pin_policy(
    const char * value,
    PinPolicy default_policy = PinPolicy::None,
    bool * valid = nullptr) {
  if (!value || *value == '\0') {
    if (valid) *valid = true;
    return default_policy;
  }
  if (detail::iequals_ascii(value, "none")) {
    if (valid) *valid = true;
    return PinPolicy::None;
  }
  if (detail::iequals_ascii(value, "pcore_phys")) {
    if (valid) *valid = true;
    return PinPolicy::PCoreFirstPhysical;
  }
  if (detail::iequals_ascii(value, "pcore_smt")) {
    if (valid) *valid = true;
    return PinPolicy::PCoreFirstSMT;
  }
  if (detail::iequals_ascii(value, "compact")) {
    if (valid) *valid = true;
    return PinPolicy::Compact;
  }
  if (valid) *valid = false;
  return default_policy;
}

inline PinPolicy parse_pin_policy_env(
    PinPolicy default_policy = PinPolicy::None,
    bool * valid = nullptr) {
  return parse_pin_policy(std::getenv("SPMV_PIN_POLICY"), default_policy, valid);
}

/*!
  Pin every thread in the active OpenMP team according to `policy`, strictly
  intersecting with the current process affinity mask from GetProcessAffinityMask.
  Returns the number of threads pinned, 0 when policy==None or unsupported platform,
  or -1 if topology query or SetThreadAffinityMask failed.
*/
inline int pin_omp_threads(PinPolicy policy) {
  if (policy == PinPolicy::None) {
    return 0;
  }
#if defined(_WIN32) && defined(_OPENMP)
  const std::vector<int> cpu_order = detail::build_pinned_cpu_order(policy);
  if (cpu_order.empty()) {
    return -1;
  }
  std::atomic<int> pinned_count(0);
  std::atomic<int> failed(0);
  #pragma omp parallel
  {
    const int tid = omp_get_thread_num();
    const int cpu = cpu_order[static_cast<size_t>(tid) % cpu_order.size()];
    const DWORD_PTR mask = (static_cast<DWORD_PTR>(1) << cpu);
    if (SetThreadAffinityMask(GetCurrentThread(), mask) != 0) {
      pinned_count.fetch_add(1, std::memory_order_relaxed);
    } else {
      failed.store(1, std::memory_order_relaxed);
    }
  }
  return failed.load(std::memory_order_relaxed)
      ? -1
      : pinned_count.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

// ============================================================================
// CSR Container & NNZ Load-Balancing Partitioner
// ============================================================================

struct CSRMatrix {
  int64_t nrows;
  int64_t ncols;
  int64_t nnz;
  int64_t * row_ptr;         //!< length nrows + 1, 64-byte aligned
  int32_t * col_idx;         //!< length nnz, 64-byte aligned
  double  * values;          //!< length nnz, 64-byte aligned
  int64_t * diag_pos;        //!< optional length nrows, 64-byte aligned (-1 if absent)
  int64_t * nnz_splits;      //!< optional length num_nnz_chunks + 1, 64-byte aligned
  int64_t   num_nnz_chunks;  //!< number of NNZ-balanced chunks (0 if not prepared)
  size_t    allocated_bytes; //!< exact retained heap bytes (for OptimizeProblemMemoryUse)
};

inline void destroy_csr(CSRMatrix * csr) {
  if (!csr) {
    return;
  }
  aligned_free_64(csr->row_ptr);
  aligned_free_64(csr->col_idx);
  aligned_free_64(csr->values);
  aligned_free_64(csr->diag_pos);
  aligned_free_64(csr->nnz_splits);
  delete csr;
}

inline CSRMatrix * allocate_csr(
    int64_t nrows,
    int64_t ncols,
    int64_t nnz,
    bool with_diag_pos) {
  if (nrows < 0 || ncols < 0 || nnz < 0) {
    return nullptr;
  }
  CSRMatrix * csr = new CSRMatrix();
  csr->nrows = nrows;
  csr->ncols = ncols;
  csr->nnz = nnz;
  csr->row_ptr = nullptr;
  csr->col_idx = nullptr;
  csr->values = nullptr;
  csr->diag_pos = nullptr;
  csr->nnz_splits = nullptr;
  csr->num_nnz_chunks = 0;
  csr->allocated_bytes = 0;

  try {
    const size_t row_ptr_len = static_cast<size_t>(nrows) + 1;
    const size_t nnz_len = static_cast<size_t>(nnz);
    const size_t diag_len = with_diag_pos ? static_cast<size_t>(nrows) : 0;

    csr->row_ptr = aligned_new_array<int64_t>(row_ptr_len);
    csr->col_idx = aligned_new_array<int32_t>(nnz_len);
    csr->values = aligned_new_array<double>(nnz_len);
    csr->diag_pos = aligned_new_array<int64_t>(diag_len);

    csr->allocated_bytes = sizeof(CSRMatrix)
        + row_ptr_len * sizeof(int64_t)
        + nnz_len * sizeof(int32_t)
        + nnz_len * sizeof(double)
        + diag_len * sizeof(int64_t);
  } catch (...) {
    destroy_csr(csr);
    throw;
  }
  return csr;
}

inline double memory_use_bytes(const CSRMatrix * csr) {
  return csr ? static_cast<double>(csr->allocated_bytes) : 0.0;
}

/*!
  Compute monotonic NNZ-balanced row splits via binary search (std::lower_bound)
  on row_ptr[0..nrows]. Fills splits[0..num_chunks] with splits[0] = 0,
  splits[num_chunks] = nrows, and splits[p] <= splits[p + 1].

  Handles all edge cases cleanly:
  - nrows == 0            : splits[0..num_chunks] = 0
  - nnz == 0 (nrows > 0)  : partitions rows evenly so every row is still zeroed
  - trailing empty rows   : covered by final chunk ending at nrows
  - single massive hub row: assigned to one chunk; adjacent chunks may be empty
  - num_chunks > nrows    : trailing/excess chunks are empty [r, r)
  - num_chunks <= 0       : returns false

  Precondition: row_ptr[0] == 0 and row_ptr[0..nrows] is monotonically non-decreasing.
*/
inline bool compute_nnz_row_splits(
    const int64_t * row_ptr,
    int64_t nrows,
    int64_t num_chunks,
    int64_t * splits) {
  if (!splits || num_chunks <= 0 || nrows < 0) {
    return false;
  }
  if (nrows == 0) {
    for (int64_t p = 0; p <= num_chunks; ++p) {
      splits[p] = 0;
    }
    return true;
  }
  if (!row_ptr || row_ptr[0] != 0) {
    return false;
  }
  assert(std::is_sorted(row_ptr, row_ptr + nrows + 1));

  const int64_t total_nnz = row_ptr[nrows];
  if (total_nnz < 0) {
    return false;
  }

  splits[0] = 0;
  splits[num_chunks] = nrows;

  if (total_nnz == 0) {
    const int64_t q = nrows / num_chunks;
    const int64_t rem = nrows % num_chunks;
    for (int64_t p = 1; p < num_chunks; ++p) {
      splits[p] = q * p + (p < rem ? p : rem);
    }
    return true;
  }

  const int64_t q = total_nnz / num_chunks;
  const int64_t rem = total_nnz % num_chunks;
  int64_t prev = 0;
  for (int64_t p = 1; p < num_chunks; ++p) {
    const int64_t target = q * p + (p < rem ? p : rem);
    const int64_t * it = std::lower_bound(row_ptr + prev, row_ptr + nrows + 1, target);
    prev = static_cast<int64_t>(it - row_ptr);
    splits[p] = prev;
  }
  return true;
}

/*!
  Precompute and attach NNZ-balanced row splits to `csr`, keeping
  csr->allocated_bytes exact for HPCG OptimizeProblemMemoryUse().
*/
inline bool prepare_nnz_splits(CSRMatrix * csr, int64_t num_chunks) {
  if (!csr) {
    return false;
  }
  if (csr->nnz_splits) {
    const size_t old_bytes =
        (static_cast<size_t>(csr->num_nnz_chunks) + 1) * sizeof(int64_t);
    aligned_free_64(csr->nnz_splits);
    csr->nnz_splits = nullptr;
    csr->num_nnz_chunks = 0;
    if (csr->allocated_bytes >= old_bytes) {
      csr->allocated_bytes -= old_bytes;
    }
  }
  if (num_chunks <= 0) {
    return false;
  }
  if (static_cast<uint64_t>(num_chunks) >
      static_cast<uint64_t>((std::numeric_limits<size_t>::max)() / sizeof(int64_t)) - 1) {
    return false;
  }

  if (csr->nrows > 0 && (!csr->row_ptr || csr->row_ptr[0] != 0 ||
      !std::is_sorted(csr->row_ptr, csr->row_ptr + csr->nrows + 1))) {
    return false;
  }

  const size_t split_len = static_cast<size_t>(num_chunks) + 1;
  int64_t * splits = aligned_new_array<int64_t>(split_len);
  if (!compute_nnz_row_splits(csr->row_ptr, csr->nrows, num_chunks, splits)) {
    aligned_free_64(splits);
    return false;
  }

  csr->nnz_splits = splits;
  csr->num_nnz_chunks = num_chunks;
  csr->allocated_bytes += split_len * sizeof(int64_t);
  return true;
}

/*!
  Synchronize diagonal entries in CSR storage after ReplaceMatrixDiagonal()
  mutates A.matrixDiagonal in place (critical for HPCG TestCG).
*/
inline void sync_diagonal(
    CSRMatrix * csr,
    const double * diag_values,
    int64_t nrows) {
  if (!csr || !csr->diag_pos || !diag_values) {
    return;
  }
  assert(nrows == csr->nrows);
  if (nrows != csr->nrows) {
    return;
  }
  const int64_t nnz = csr->nnz;
  const int64_t * const diag_pos = csr->diag_pos;
  double * const values = csr->values;
  for (int64_t i = 0; i < nrows; ++i) {
    const int64_t pos = diag_pos[i];
    if (pos >= 0 && pos < nnz) {
      values[pos] = diag_values[i];
    }
  }
}

namespace detail {

template <typename ColIdxT>
inline bool fill_csr_row(
    int64_t i,
    int64_t ncols,
    int64_t start,
    int64_t end,
    bool track_diag,
    ColIdxT * const * mtx_ind,
    double * const * mtx_vals,
    double * const * mtx_diag,
    int32_t * col_idx,
    double * values,
    int64_t * diag_pos) {
  const ColIdxT * const cur_inds = mtx_ind[i];
  const double  * const cur_vals = mtx_vals[i];
  const double  * const cur_diag = track_diag ? mtx_diag[i] : nullptr;
  const int64_t row_len = end - start;
  if (row_len > 0 && (!cur_inds || !cur_vals)) {
    return false;
  }

  int64_t found_diag = -1;
  for (int64_t j = 0; j < row_len; ++j) {
    const int64_t col = static_cast<int64_t>(cur_inds[j]);
    assert(col >= 0 && col < ncols);
    if (col < 0 || col >= ncols) {
      return false;
    }
    col_idx[start + j] = static_cast<int32_t>(col);
    values[start + j] = cur_vals[j];
    if (track_diag && (cur_vals + j == cur_diag)) {
      found_diag = start + j;
    }
  }
  if (track_diag) {
    if (cur_diag != nullptr && found_diag < 0) {
      return false;
    }
    diag_pos[i] = found_diag;
  }
  return true;
}

} // namespace detail

/*!
  Build a contiguous 64-byte aligned CSR matrix from row-pointer arrays
  (such as HPCG's double** matrixValues and local_int_t** mtxIndL).
  Does NOT free or mutate the caller's original arrays.

  When parallel_build=true (and OpenMP is enabled), Phase 1 computes row_ptr
  sequentially and Phase 2 fills col_idx/values/diag_pos in parallel with
  static scheduling for parallel first-touch page initialization.

  Notes for reuse (e.g. Step 3 microbenchmark):
  - Avoid signed char for RowLenT if any row can have >= 128 nonzeros (use int32_t/int64_t/uint8_t).
  - Pass mtx_diag = nullptr when diagonal tracking is not needed; when non-null, each
    mtx_diag[i] must point to the diagonal element within mtx_vals[i] (as in HPCG).
*/
template <typename RowLenT, typename ColIdxT>
inline CSRMatrix * build_csr_from_row_pointers(
    int64_t nrows,
    int64_t ncols,
    const RowLenT * nonzeros_in_row,
    ColIdxT * const * mtx_ind,
    double * const * mtx_vals,
    double * const * mtx_diag,
    bool parallel_build = false) {
  if (nrows < 0 || ncols < 0) {
    return nullptr;
  }
  if (nrows > 0 && (!nonzeros_in_row || !mtx_ind || !mtx_vals)) {
    return nullptr;
  }
  if (ncols > static_cast<int64_t>((std::numeric_limits<int32_t>::max)()) + 1) {
    return nullptr;
  }

  int64_t total_nnz = 0;
  for (int64_t i = 0; i < nrows; ++i) {
    const int64_t row_len = static_cast<int64_t>(nonzeros_in_row[i]);
    if (row_len < 0 || row_len > (std::numeric_limits<int64_t>::max)() - total_nnz) {
      return nullptr;
    }
    total_nnz += row_len;
  }

  const bool track_diag = (mtx_diag != nullptr);
  CSRMatrix * csr = allocate_csr(nrows, ncols, total_nnz, track_diag);
  if (!csr) {
    return nullptr;
  }

  int64_t * const row_ptr = csr->row_ptr;
  int32_t * const col_idx = csr->col_idx;
  double  * const values  = csr->values;
  int64_t * const diag_pos = csr->diag_pos;

  // Phase 1: sequential prefix sum into row_ptr
  int64_t offset = 0;
  row_ptr[0] = 0;
  for (int64_t i = 0; i < nrows; ++i) {
    offset += static_cast<int64_t>(nonzeros_in_row[i]);
    row_ptr[i + 1] = offset;
  }
  assert(offset == total_nnz);

  // Phase 2: row data fill (optional OpenMP static first-touch)
#ifdef _OPENMP
  if (parallel_build && nrows > 0) {
    std::atomic<int> bad_col(0);
    #pragma omp parallel for schedule(static)
    for (int64_t i = 0; i < nrows; ++i) {
      if (!detail::fill_csr_row(
              i, ncols, row_ptr[i], row_ptr[i + 1], track_diag,
              mtx_ind, mtx_vals, mtx_diag, col_idx, values, diag_pos)) {
        bad_col.store(1, std::memory_order_relaxed);
      }
    }
    if (bad_col.load(std::memory_order_relaxed) != 0) {
      destroy_csr(csr);
      return nullptr;
    }
    return csr;
  }
#else
  (void)parallel_build;
#endif

  for (int64_t i = 0; i < nrows; ++i) {
    if (!detail::fill_csr_row(
            i, ncols, row_ptr[i], row_ptr[i + 1], track_diag,
            mtx_ind, mtx_vals, mtx_diag, col_idx, values, diag_pos)) {
      destroy_csr(csr);
      return nullptr;
    }
  }
  return csr;
}

// ============================================================================
// Shared Row Dot-Product Helpers
// ============================================================================

namespace detail {

inline double spmv_csr_row_scalar(
    const int32_t * SPMV_RESTRICT col_idx,
    const double * SPMV_RESTRICT values,
    const double * SPMV_RESTRICT x,
    int64_t start,
    int64_t end) {
  double sum = 0.0;
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#elif defined(__GNUC__) && (__GNUC__ >= 14)
#pragma GCC novector
#elif defined(_MSC_VER)
#pragma loop(no_vector)
#endif
  for (int64_t j = start; j < end; ++j) {
    sum += values[j] * x[col_idx[j]];
  }
  return sum;
}

#if SPMV_HAVE_AVX2_FMA
inline double hsum256_pd(__m256d v) {
  const __m128d lo = _mm256_castpd256_pd128(v);
  const __m128d hi = _mm256_extractf128_pd(v, 1);
  const __m128d s2 = _mm_add_pd(lo, hi);
  const __m128d sh = _mm_unpackhi_pd(s2, s2);
  return _mm_cvtsd_f64(_mm_add_sd(s2, sh));
}

/*!
  2-accumulator 8-wide unrolled AVX2+FMA3 gather row dot product (12-instruction
  hot loop body), followed by 4-wide gather cleanup and straight-line 0..3 tail.
*/
inline double spmv_csr_row_avx2(
    const int32_t * SPMV_RESTRICT col_idx,
    const double * SPMV_RESTRICT values,
    const double * SPMV_RESTRICT x,
    int64_t start,
    int64_t end) {
  int64_t j = start;
  __m256d acc0 = _mm256_setzero_pd();
  __m256d acc1 = _mm256_setzero_pd();

  for (; end - j >= 8; j += 8) {
    const __m128i idx0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(col_idx + j));
    const __m256d x0   = _mm256_i32gather_pd(x, idx0, 8);
    const __m256d v0   = _mm256_loadu_pd(values + j);
    acc0 = _mm256_fmadd_pd(v0, x0, acc0);

    const __m128i idx1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(col_idx + j + 4));
    const __m256d x1   = _mm256_i32gather_pd(x, idx1, 8);
    const __m256d v1   = _mm256_loadu_pd(values + j + 4);
    acc1 = _mm256_fmadd_pd(v1, x1, acc1);
  }

  for (; end - j >= 4; j += 4) {
    const __m128i idx0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(col_idx + j));
    const __m256d x0   = _mm256_i32gather_pd(x, idx0, 8);
    const __m256d v0   = _mm256_loadu_pd(values + j);
    acc0 = _mm256_fmadd_pd(v0, x0, acc0);
  }

  double tail = 0.0;
  const int64_t rem = end - j;
  assert(rem >= 0 && rem < 4);
  if (rem == 3) {
    tail = (values[j] * x[col_idx[j]] + values[j + 1] * x[col_idx[j + 1]])
         + values[j + 2] * x[col_idx[j + 2]];
  } else if (rem == 2) {
    tail = values[j] * x[col_idx[j]] + values[j + 1] * x[col_idx[j + 1]];
  } else if (rem == 1) {
    tail = values[j] * x[col_idx[j]];
  }

  return hsum256_pd(_mm256_add_pd(acc0, acc1)) + tail;
}
#endif // SPMV_HAVE_AVX2_FMA

inline double spmv_csr_row_dispatch(
    const int32_t * SPMV_RESTRICT col_idx,
    const double * SPMV_RESTRICT values,
    const double * SPMV_RESTRICT x,
    int64_t start,
    int64_t end) {
#if SPMV_HAVE_AVX2_FMA
  return spmv_csr_row_avx2(col_idx, values, x, start, end);
#else
  return spmv_csr_row_scalar(col_idx, values, x, start, end);
#endif
}

} // namespace detail

// ============================================================================
// CSR SpMV Kernels (Stages 1..4)
// ============================================================================

/*!
  Stage 1 (v1_csr): Pure scalar sequential CSR SpMV kernel.
  Explicitly disables auto-vectorization locally so Stage 1 cleanly isolates
  contiguous CSR memory layout & hardware prefetching from Stage 2 SIMD gains.
*/
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline, optimize("no-tree-vectorize")))
#elif defined(__clang__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
inline void spmv_csr_scalar(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y) {
  const int64_t nrows = csr.nrows;
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  for (int64_t i = 0; i < nrows; ++i) {
    y[i] = detail::spmv_csr_row_scalar(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
  }
}

/*!
  Stage 2 (v2_csr_simd): Single-threaded AVX2+FMA3 general CSR SpMV kernel.
  Cleanly falls back to scalar when AVX2 or FMA3 is unavailable.
*/
inline void spmv_csr_avx2(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y) {
  const int64_t nrows = csr.nrows;
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  for (int64_t i = 0; i < nrows; ++i) {
    y[i] = detail::spmv_csr_row_dispatch(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
  }
}

/*!
  Stage 3 (v3_csr_omp_static): OpenMP row-static AVX2+FMA3 CSR SpMV kernel.
  Falls back to single-threaded spmv_csr_avx2 when OpenMP is disabled.
*/
inline void spmv_csr_avx2_omp_static(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y) {
#ifdef _OPENMP
  const int64_t nrows = csr.nrows;
  if (nrows <= 0) {
    return;
  }
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  #pragma omp parallel for schedule(static)
  for (int64_t i = 0; i < nrows; ++i) {
    y[i] = detail::spmv_csr_row_dispatch(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
  }
#else
  spmv_csr_avx2(csr, x, y);
#endif
}

/*!
  OpenMP guided-scheduled AVX2+FMA3 CSR SpMV kernel (A/B baseline vs NNZ-balancing).
*/
inline void spmv_csr_avx2_omp_guided(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y) {
#ifdef _OPENMP
  const int64_t nrows = csr.nrows;
  if (nrows <= 0) {
    return;
  }
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  #pragma omp parallel for schedule(guided)
  for (int64_t i = 0; i < nrows; ++i) {
    y[i] = detail::spmv_csr_row_dispatch(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
  }
#else
  spmv_csr_avx2(csr, x, y);
#endif
}

/*!
  Stage 3 NNZ-balanced static AVX2+FMA3 CSR SpMV kernel (1 split per thread).
  Reuses csr.nnz_splits directly when prepared with num_nnz_chunks == omp_get_max_threads();
  otherwise computes splits into a small local buffer (zero heap alloc for <= 256 chunks).
*/
inline void spmv_csr_avx2_omp_nnz_static(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y) {
#ifdef _OPENMP
  const int64_t nrows = csr.nrows;
  if (nrows <= 0) {
    return;
  }
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  const int64_t nchunks = (std::max)(static_cast<int64_t>(1), static_cast<int64_t>(omp_get_max_threads()));
  int64_t stack_splits[257];
  std::vector<int64_t> heap_splits;
  const int64_t * splits_ptr = nullptr;

  if (csr.nnz_splits != nullptr && csr.num_nnz_chunks == nchunks) {
    splits_ptr = csr.nnz_splits;
  } else {
    int64_t * local = stack_splits;
    if (nchunks > 256) {
      heap_splits.resize(static_cast<size_t>(nchunks) + 1);
      local = heap_splits.data();
    }
    if (!compute_nnz_row_splits(row_ptr, nrows, nchunks, local)) {
      spmv_csr_avx2_omp_static(csr, x, y);
      return;
    }
    splits_ptr = local;
  }

  const int64_t * SPMV_RESTRICT splits = splits_ptr;
  #pragma omp parallel for schedule(static, 1)
  for (int64_t c = 0; c < nchunks; ++c) {
    const int64_t r_begin = splits[c];
    const int64_t r_end   = splits[c + 1];
    for (int64_t i = r_begin; i < r_end; ++i) {
      y[i] = detail::spmv_csr_row_dispatch(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
    }
  }
#else
  spmv_csr_avx2(csr, x, y);
#endif
}

/*!
  Stage 3 (v4_csr_omp_bal): NNZ-balanced dynamic AVX2+FMA3 CSR SpMV kernel.
  Dispatches oversubscribed equal-NNZ chunks with schedule(dynamic, 1), balancing
  both skewed row lengths and heterogeneous P/E-core execution speeds.
  Contract: when csr.nnz_splits is precomputed via prepare_nnz_splits(), those
  precomputed splits take precedence over chunks_per_thread (callers changing
  thread counts in microbenchmarks should re-call prepare_nnz_splits() or leave
  csr.nnz_splits == nullptr). Otherwise computes K * T splits locally (zero heap
  alloc for <= 1024 chunks).
*/
inline void spmv_csr_avx2_omp_nnz_dynamic(
    const CSRMatrix & csr,
    const double * SPMV_RESTRICT x,
    double * SPMV_RESTRICT y,
    int64_t chunks_per_thread = 8) {
#ifdef _OPENMP
  const int64_t nrows = csr.nrows;
  if (nrows <= 0) {
    return;
  }
  const int64_t * SPMV_RESTRICT row_ptr = csr.row_ptr;
  const int32_t * SPMV_RESTRICT col_idx = csr.col_idx;
  const double  * SPMV_RESTRICT values  = csr.values;

  int64_t nchunks = 0;
  int64_t stack_splits[1025];
  std::vector<int64_t> heap_splits;
  const int64_t * splits_ptr = nullptr;

  if (csr.nnz_splits != nullptr && csr.num_nnz_chunks > 0) {
    nchunks = csr.num_nnz_chunks;
    splits_ptr = csr.nnz_splits;
  } else {
    const int64_t k = (std::max)(static_cast<int64_t>(1), chunks_per_thread);
    const int64_t t = (std::max)(static_cast<int64_t>(1), static_cast<int64_t>(omp_get_max_threads()));
    if (k > (std::numeric_limits<int64_t>::max)() / t) {
      spmv_csr_avx2_omp_static(csr, x, y);
      return;
    }
    nchunks = k * t;
    int64_t * local = stack_splits;
    if (nchunks > 1024) {
      heap_splits.resize(static_cast<size_t>(nchunks) + 1);
      local = heap_splits.data();
    }
    if (!compute_nnz_row_splits(row_ptr, nrows, nchunks, local)) {
      spmv_csr_avx2_omp_static(csr, x, y);
      return;
    }
    splits_ptr = local;
  }

  const int64_t * SPMV_RESTRICT splits = splits_ptr;
  #pragma omp parallel for schedule(dynamic, 1)
  for (int64_t c = 0; c < nchunks; ++c) {
    const int64_t r_begin = splits[c];
    const int64_t r_end   = splits[c + 1];
    for (int64_t i = r_begin; i < r_end; ++i) {
      y[i] = detail::spmv_csr_row_dispatch(col_idx, values, x, row_ptr[i], row_ptr[i + 1]);
    }
  }
#else
  (void)chunks_per_thread;
  spmv_csr_avx2(csr, x, y);
#endif
}

} // namespace spmv_csr

#endif // SPMV_CSR_HPP
