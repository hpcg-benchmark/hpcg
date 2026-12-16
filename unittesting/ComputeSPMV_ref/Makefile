# Run "make check" for a serial build, or "make check-all" for both builds.
SRCD = ../../src
SOURCES = main.cpp $(SRCD)/GenerateProblem_ref.cpp $(SRCD)/SetupHalo_ref.cpp \
          $(SRCD)/ComputeSPMV_ref.cpp
FLAGS = -I$(SRCD) -DHPCG_NO_MPI
OMPFLAGS ?= -fopenmp

.PHONY: check check-omp check-all clean

check:
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(FLAGS) -DHPCG_NO_OPENMP $(SOURCES) $(LDFLAGS) $(LDLIBS) -o test_spmv
	./test_spmv

check-omp:
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(FLAGS) $(OMPFLAGS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o test_spmv_omp
	./test_spmv_omp

check-all: check check-omp

clean:
	$(RM) test_spmv test_spmv_omp test_spmv.exe test_spmv_omp.exe
