@echo off
setlocal
set GCC=C:\MinGW\bin\gcc.exe
set ROOT=%~dp0..\..
set OUTDIR=%ROOT%\build\generated
set EXE=%OUTDIR%\probe_liblua_bench.exe
set LOG=%OUTDIR%\bench_liblua_load.txt
set DLL=E:\YZST_bc_backup\liblua.dll.game_official.bak
set SRC=E:\YSZT_lua_decrypted\src
set BC=%OUTDIR%\yzst_luac32

if not exist "%OUTDIR%" mkdir "%OUTDIR%"
"%GCC%" -O2 -s -o "%EXE%" "%~dp0probe_liblua_bench.c" || exit /b 1
echo === official + source ===
"%EXE%" "%DLL%" "%SRC%" source "%OUTDIR%\bench_official_source.txt" "official_source"
echo === official + LNUM bytecode ===
"%EXE%" "%DLL%" "%BC%" bytecode "%OUTDIR%\bench_official_lnum_bc.txt" "official_lnum_bc"
echo.
echo Tip: use run_four_way_bench.bat for the full 4-arm comparison.
endlocal
