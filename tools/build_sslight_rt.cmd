@echo off
rem Compiles src/host/sslight_rt.hlsl (ray-traced shadows: shader model 6.5, inline ray queries) into
rem src/host/sslight_rt.h with the Windows SDK's dxc. Run after changing the .hlsl; the header is kept in the tree.
setlocal
set DXC=
for /d %%v in ("%ProgramFiles(x86)%\Windows Kits\10\bin\10.*") do if exist "%%v\x86\dxc.exe" set DXC=%%v\x86\dxc.exe
if "%DXC%"=="" (echo dxc.exe not found in the Windows SDK & exit /b 1)
set SRC=%~dp0..\src\host\sslight_rt.hlsl
set OUT=%~dp0..\src\host
"%DXC%" -nologo -T vs_6_5 -E VSMain -O3 -Fh "%OUT%\sslight_rt_vs.h" -Vn kSsRtVS "%SRC%" || exit /b 1
"%DXC%" -nologo -T ps_6_5 -E RtPS -O3 -Fh "%OUT%\sslight_rt_ps.h" -Vn kSsRtPS "%SRC%" || exit /b 1
echo built sslight_rt_vs.h, sslight_rt_ps.h
