#include <iostream>

#include "ComputeSPMV_ref.hpp"
#include "GenerateProblem_ref.hpp"
#include "SetupHalo_ref.hpp"

// Sum a one-dimensional three-point stencil, clipped at the two ends.
static double axisSum(const double *v, int i, int n) {
  return v[i] + (i > 0 ? v[i-1] : 0.0) + (i+1 < n ? v[i+1] : 0.0);
}

template<int nx, int ny, int nz>
static int checkGrid(const double (&a)[nx], const double (&b)[ny], const double (&c)[nz]) {
  const int n = nx*ny*nz;
  double input[n], output[n], expected[n];
  Vector x = {n, input, 0}, y = {n, output, 0};

  // The stencil is 27 times the identity minus a 3x3x3 box sum.
  // For a separable input the box sum factors into three axis sums.
  // These small integers and all intermediate results are exact in double.
  for (int k = 0; k < nz; ++k) {
    for (int j = 0; j < ny; ++j) {
      for (int i = 0; i < nx; ++i) {
        const int row = (k*ny + j)*nx + i;
        input[row] = a[i]*b[j]*c[k];
        expected[row] = 27.0*input[row] -
            axisSum(a, i, nx)*axisSum(b, j, ny)*axisSum(c, k, nz);
        output[row] = expected[row] + 1.0;  // Detect missing writes without relying on NaNs.
      }
    }
  }

  Geometry *geom = new Geometry();
  geom->size = geom->npx = geom->npy = geom->npz = 1;
  geom->nx = geom->gnx = nx;
  geom->ny = geom->gny = ny;
  geom->nz = geom->gnz = nz;
  SparseMatrix A;
  InitializeSparseMatrix(A, geom);
  GenerateProblem_ref(A, 0, 0, 0);
  SetupHalo_ref(A);
  const int status = ComputeSPMV_ref(A, x, y);
  DeleteMatrix(A);  // Also deletes geom.

  if (status != 0) {
    std::cerr << nx << "x" << ny << "x" << nz
              << ": ComputeSPMV_ref returned " << status << std::endl;
    return 1;
  }
  for (int row = 0; row < n; ++row) {
    if (output[row] != expected[row]) {
      std::cerr << nx << "x" << ny << "x" << nz << " row " << row
                << " (" << row%nx << "," << (row/nx)%ny << "," << row/(nx*ny) << ")"
                << ": expected " << expected[row]
                << ", got " << output[row] << std::endl;
      return 1;
    }
  }
  std::cout << "ComputeSPMV_ref passed " << nx << "x" << ny << "x" << nz
            << " (" << n << " rows)" << std::endl;
  return 0;
}

int main() {
  // Distinct prime factors give each column a unique signed input value.
  const double a[] = {2, -3, 5};
  const double b[] = {-7, 11, 13, -17};
  const double c[] = {19, -23, 29, 31, 37};
  if (checkGrid(a, b, c)) return 1;

  // A single plane clips both sides of the first axis.
  const double plane[] = {7};
  const double pair[] = {-11, 13};
  return checkGrid(plane, pair, a);
}
