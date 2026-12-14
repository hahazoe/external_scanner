@echo off
setlocal EnableExtensions
set GCC=C:\MinGW\bin\gcc.exe
set ROOT=%~dp0..\..
set OUTDIR=%ROOT%\build\generated
set EXE=%OUTDIR%\probe_liblua_bench.exe
set SRC=E:\YSZT_lua_decrypted\src
set LJ_DLL=%~dp0..\..\..\LuaJIT\src\liblua.dll
set OFF_DLL=E:\YZST_bc_backup\liblua.dll.game_official.bak
set LJBC=%OUTDIR%\yzst_ljbc
set LNUMBC=%OUTDIR%\yzst_luac32
set LOG1=%OUTDIR%\bench_arm1_lj_source.txt
set LOG2=%OUTDIR%\bench_arm2_lj_bytecode.txt
set LOG3=%OUTDIR%\bench_arm3_official_source.txt
set LOG4=%OUTDIR%\bench_arm4_official_lnum_bc.txt
set FINAL=%OUTDIR%\bench_four_way_load.txt

if not exist "%OUTDIR%" mkdir "%OUTDIR%"

if not exist "%LJ_DLL%" (
  echo [ERROR] LuaJIT liblua.dll missing: %LJ_DLL%
  exit /b 1
)
if not exist "%OFF_DLL%" (
  echo [ERROR] official liblua missing: %OFF_DLL%
  exit /b 1
)

echo === Step 0: ensure LuaJIT bytecode tree ===
if not exist "%LJBC%\tbx" (
  call "%~dp0compile_lj_bytecode.bat"
  if errorlevel 1 exit /b 1
) else (
  echo [skip] %LJBC% already present
)

if not exist "%LNUMBC%\tbx" (
  echo [ERROR] LNUM bytecode missing: %LNUMBC%
  exit /b 1
)

echo.
echo === Build probe ===
"%GCC%" -O2 -s -o "%EXE%" "%~dp0probe_liblua_bench.c"
if errorlevel 1 exit /b 1

echo.
echo === Arm1: LuaJIT int64 + source ===
"%EXE%" "%LJ_DLL%" "%SRC%" source "%LOG1%" "1_LJ_source"
if errorlevel 1 exit /b 1

echo.
echo === Arm2: LuaJIT int64 + LJ bytecode ===
"%EXE%" "%LJ_DLL%" "%LJBC%" bytecode "%LOG2%" "2_LJ_bytecode"
if errorlevel 1 exit /b 1

echo.
echo === Arm3: official LNUM + source ===
"%EXE%" "%OFF_DLL%" "%SRC%" source "%LOG3%" "3_official_source"
if errorlevel 1 exit /b 1

echo.
echo === Arm4: official LNUM + LNUM bytecode ===
"%EXE%" "%OFF_DLL%" "%LNUMBC%" bytecode "%LOG4%" "4_official_lnum_bc"
if errorlevel 1 exit /b 1

echo.
echo === Merge report ===
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0merge_four_way_bench.ps1" -Log1 "%LOG1%" -Log2 "%LOG2%" -Log3 "%LOG3%" -Log4 "%LOG4%" -OutPath "%FINAL%"
if errorlevel 1 exit /b 1

echo.
echo --- %FINAL% ---
type "%FINAL%"
endlocal
exit /b 0
