@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0.."
if not exist build mkdir build
if not exist build\obj_bench mkdir build\obj_bench
cl /nologo /O2 /arch:AVX2 /openmp /EHsc /DNDEBUG /I src ^
   /Fo:build\obj_bench\ /Fe:build\spmv_bench.exe scripts\spmv_bench.cpp > build\build_bench.log 2>&1
echo BUILD_BENCH_EXIT=%ERRORLEVEL%
if not "%ERRORLEVEL%"=="0" exit /b %ERRORLEVEL%
cl /nologo /O2 /arch:AVX2 /openmp /EHsc /DNDEBUG /I src ^
   /Fo:build\obj_bench\ /Fe:build\bw_bench.exe scripts\bw_bench.cpp > build\build_bw.log 2>&1
echo BUILD_BW_EXIT=%ERRORLEVEL%
exit /b %ERRORLEVEL%