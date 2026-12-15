@echo off
rem Path-safe equivalent of src\build.cmd Release (that script breaks on folders with spaces).
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
set "LL=%CD%\tools\llvm\bin"
if not exist "build\Release\CMakeCache.txt" (
  cmake -S . -B build\Release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl "-DCMAKE_LINKER=%LL%\lld-link.exe" || exit /b 1
)
cmake --build build\Release || exit /b 1
