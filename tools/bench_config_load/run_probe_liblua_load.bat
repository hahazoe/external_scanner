@echo off
setlocal
set GCC=C:\MinGW\bin\gcc.exe
set ROOT=%~dp0..\..
set OUTDIR=%ROOT%\build\generated
set EXE=%OUTDIR%\probe_liblua_load.exe
set LOG=%OUTDIR%\liblua_load_probe.log
set DLL=E:\YZST\liblua.dll

if not exist "%OUTDIR%" mkdir "%OUTDIR%"
"%GCC%" -O2 -s -o "%EXE%" "%~dp0probe_liblua_load.c" -lkernel32 || exit /b 1
echo built %EXE%
"%EXE%" "%DLL%" "%LOG%"
echo.
echo --- log: %LOG% ---
type "%LOG%"
endlocal
