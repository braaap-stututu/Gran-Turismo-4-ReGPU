@echo off
rem Builds tools\native_check.cpp and runs it on a GT4_VU1_RECORD file: tools\native_check.cmd REC [itop]
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
set "ROOT=%~dp0.."
set "OUT=%ROOT%\build\native_check"
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%OUT%"
"%ROOT%\tools\llvm\bin\clang-cl.exe" --target=i686-pc-windows-msvc -m32 -msse4.1 -fno-strict-aliasing /O2 /EHsc -std:c++20 /MT /DNDEBUG -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS "-I%ROOT%\src" "%ROOT%\tools\native_check.cpp" "%ROOT%\src\hal\vu1_fast.cpp" /Fe:native_check.exe || exit /b 1
"%OUT%\native_check.exe" "%~1" %2
