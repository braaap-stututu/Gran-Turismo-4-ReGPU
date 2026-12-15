@echo off
rem build-pgo.cmd <folder> <mode> [pgd]: native-renderer built in build\<folder> with GT4_PGO=<mode> (off, ltcg, gen, use) and MSVC link.exe.
rem PGO: build-pgo.cmd pgogen gen; run build\pgogen\gt4pc.exe through races (GT4_RUN_SECONDS, pgort140.dll beside the exe it runs as;
rem the counts go to gt4pc-gt4pc!N.pgc in its working folder); move those beside build\pgogen\gt4pc.pgd; pgomgr /merge *.pgc gt4pc.pgd;
rem then build-pgo.cmd pgouse use "%CD%\build\pgogen\gt4pc.pgd". docs/NATIVE-RENDERER.md, "PGO".
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
set "PGD=%~3"
if "%PGD%"=="" set "PGD=%CD%\build\%~1\gt4pc.pgd"
if not exist "build\%~1\CMakeCache.txt" (
  cmake -S . -B build\%~1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DCMAKE_LINKER=link.exe -DGT4_PGO=%~2 "-DGT4_PGO_PGD=%PGD%" || exit /b 1
)
cmake --build build\%~1 || exit /b 1
