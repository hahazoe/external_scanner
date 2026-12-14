@echo off
setlocal
cd /d "%~dp0"

set "LJ_DIR=%~dp0..\..\..\LuaJIT\src"
set "LJ_EXE=%LJ_DIR%\luajit.exe"
set "OUTDIR=%~dp0..\..\build\generated\yzst_ljbc"

if not exist "%LJ_EXE%" (
  echo [ERROR] luajit.exe not found: %LJ_EXE%
  exit /b 1
)
if not exist "%LJ_DIR%\liblua.dll" (
  echo [ERROR] liblua.dll not found: %LJ_DIR%\liblua.dll
  exit /b 1
)

echo Using luajit: %LJ_EXE%
echo OUT: %OUTDIR%
set "LJBC_OUT=%OUTDIR%"
set "YZST_LUA_ROOT=E:\YSZT_lua_decrypted"

pushd "%LJ_DIR%"
"%LJ_EXE%" "%~dp0compile_lj_bytecode.lua"
set RC=%ERRORLEVEL%
popd
if not "%RC%"=="0" (
  echo [X] compile_lj_bytecode failed
  exit /b %RC%
)

echo.
echo Sample header (first tbx .luac):
for %%F in ("%OUTDIR%\tbx\*.luac") do (
  powershell -NoProfile -Command "$b=[IO.File]::ReadAllBytes('%%F')[0..2]; Write-Host (('header=' + (($b|ForEach-Object{$_.ToString('X2')}) -join ' ')) + ' file=' + (Split-Path '%%F' -Leaf))"
  goto :done_sample
)
:done_sample
echo [OK] yzst_ljbc ready
endlocal
exit /b 0
