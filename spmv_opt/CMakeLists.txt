# SPDX-License-Identifier: BSD-3-Clause
# SPDX-FileCopyrightText: 2026 Drizel-zhui
cmake_minimum_required(VERSION 3.18)
project(spmv_opt VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SPMV_OPT_OPENMP "Enable OpenMP row-parallel kernels" ON)
option(SPMV_OPT_NATIVE "Compile for the host ISA (-march=native)" ON)
option(SPMV_OPT_ENABLE_CUDA "Build the CUDA GPU SpMV benchmark (requires nvcc)" OFF)

add_library(spmv_opt STATIC src/spmv.cpp)
target_include_directories(spmv_opt PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)

if(MSVC)
  target_compile_options(spmv_opt PRIVATE /O2 /arch:AVX512)
else()
  target_compile_options(spmv_opt PRIVATE -O3 -Wall -Wextra)
  if(SPMV_OPT_NATIVE)
    target_compile_options(spmv_opt PRIVATE -march=native)
  endif()
endif()

if(SPMV_OPT_OPENMP)
  find_package(OpenMP REQUIRED)
  target_link_libraries(spmv_opt PUBLIC OpenMP::OpenMP_CXX)
endif()

add_executable(spmv_bench bench/spmv_bench.cpp)
target_link_libraries(spmv_bench PRIVATE spmv_opt)
if(SPMV_OPT_OPENMP)
  target_link_libraries(spmv_bench PRIVATE OpenMP::OpenMP_CXX)
endif()

enable_testing()
add_executable(test_spmv tests/test_spmv.cpp)
target_link_libraries(test_spmv PRIVATE spmv_opt)
if(SPMV_OPT_OPENMP)
  target_link_libraries(test_spmv PRIVATE OpenMP::OpenMP_CXX)
endif()
add_test(NAME test_spmv COMMAND test_spmv)

add_executable(spmv_stream_cpu bench/stream_cpu.cpp)
if(SPMV_OPT_OPENMP)
  target_link_libraries(spmv_stream_cpu PRIVATE OpenMP::OpenMP_CXX)
endif()

if(SPMV_OPT_ENABLE_CUDA)
  enable_language(CUDA)
  find_package(CUDAToolkit REQUIRED)
  # T4 is sm_75; override on the command line for another GPU.
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    set(CMAKE_CUDA_ARCHITECTURES 75)
  endif()
  add_executable(spmv_bench_gpu cuda/bench_gpu.cu)
  target_link_libraries(spmv_bench_gpu PRIVATE spmv_opt)
  set_target_properties(spmv_bench_gpu PROPERTIES CUDA_STANDARD 17)
  add_executable(spmv_stream_gpu cuda/stream_gpu.cu)
  set_target_properties(spmv_stream_gpu PROPERTIES CUDA_STANDARD 17)
  # Optional external baseline: NVIDIA cuSPARSE generic CSR SpMV.
  add_executable(spmv_bench_cusparse cuda/bench_cusparse.cu)
  target_link_libraries(spmv_bench_cusparse PRIVATE spmv_opt CUDA::cusparse)
  set_target_properties(spmv_bench_cusparse PROPERTIES CUDA_STANDARD 17)
endif()
