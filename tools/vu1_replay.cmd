@echo off
rem Builds tools\vu1_replay.cpp with the translated code (vu1_gen.cpp, MSVC) and with what the game runs (vu1_fast.cpp, tools\llvm clang-cl), replays a GT4_VU1_RECORD file
rem through both and compares. Usage: tools\vu1_replay.cmd D:\path\vu1.rec
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "tokens=*" %%i in ('call "%VSWHERE%" -latest -products * -property installationPath') do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
set "ROOT=%~dp0.."
set "OUT=%ROOT%\build\vu1_replay"
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%OUT%"
cl /nologo /O2 /EHsc -std:c++20 /MT /arch:SSE2 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS "-I%ROOT%\src" "%ROOT%\tools\vu1_replay.cpp" "%ROOT%\src\hal\vu1_gen.cpp" /Fe:replay_msvc.exe >msvc.log || (type msvc.log & exit /b 1)
"%ROOT%\tools\llvm\bin\clang-cl.exe" --target=i686-pc-windows-msvc -m32 -msse4.1 -fno-strict-aliasing /O2 /EHsc -std:c++20 /MT /DNDEBUG -D_CRT_SECURE_NO_WARNINGS "-I%ROOT%\src" "%ROOT%\tools\vu1_replay.cpp" "%ROOT%\src\hal\vu1_fast.cpp" /Fe:replay_clang.exe || exit /b 1
"%OUT%\replay_msvc.exe" "%~1" msvc.txt fast
"%OUT%\replay_clang.exe" "%~1" clang.txt fast
"%OUT%\replay_msvc.exe" "%~1" msvc.txt
"%OUT%\replay_clang.exe" "%~1" clang.txt
fc /b msvc.txt clang.txt >nul && echo vu1_replay: identical || echo vu1_replay: DIFFERENT
