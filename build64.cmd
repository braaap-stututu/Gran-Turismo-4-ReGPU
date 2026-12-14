@echo off
rem Configure and build the 64-bit gt4pc (docs/X64.md). Usage: build64.cmd [Debug|Release]
rem clang-cl from tools\llvm: MSVC has no System V calling convention, which the game side uses.
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=Release
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "tokens=*" %%i in ('call "%VSWHERE%" -latest -products * -property installationPath') do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul || exit /b 1
set "LLVM=%~dp0tools\llvm\bin"
set "LLVM=%LLVM:\=/%"
if not exist "%~dp0build\%CONFIG%\CMakeCache.txt" (
    cmake -S "%~dp0." -B "%~dp0build\%CONFIG%" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% "-DCMAKE_C_COMPILER=%LLVM%/clang-cl.exe" "-DCMAKE_CXX_COMPILER=%LLVM%/clang-cl.exe" "-DCMAKE_LINKER=%LLVM%/lld-link.exe" "-DCMAKE_MT=mt" %GT4_CMAKE_ARGS% || exit /b 1
)
cmake --build "%~dp0build\%CONFIG%" -- -k 0 || exit /b 1
