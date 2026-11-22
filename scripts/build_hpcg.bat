@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0.."
if not exist build mkdir build
if not exist build\obj_base mkdir build\obj_base
if not exist build\obj_opt mkdir build\obj_opt

if /I "%~1"=="base" goto base
if /I "%~1"=="opt" goto opt

echo usage: build_hpcg.bat base^|opt
exit /b 2

:base
cl /nologo /O2 /openmp /EHsc /DNDEBUG /DHPCG_NO_MPI /I core\src ^
   /Fo:build\obj_base\ /Fe:build\xhpcg_base.exe core\src\*.cpp > build\build_base.log 2>&1
echo BUILD_BASE_EXIT=%ERRORLEVEL%
exit /b %ERRORLEVEL%

:opt
cl /nologo /O2 /arch:AVX2 /openmp /EHsc /DNDEBUG /DHPCG_NO_MPI /DHPCG_CONTIGUOUS_ARRAYS /I core\src ^
   /Fo:build\obj_opt\ /Fe:build\xhpcg_opt.exe core\src\*.cpp > build\build_opt.log 2>&1
echo BUILD_OPT_EXIT=%ERRORLEVEL%
exit /b %ERRORLEVEL%
