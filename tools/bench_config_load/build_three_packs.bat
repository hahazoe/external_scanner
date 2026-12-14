@echo off
setlocal
cd /d "%~dp0"

set "PYTHON=E:\msys64\mingw64\bin\python.exe"
if not defined LJ_EXE set "LJ_EXE=%~dp0..\..\..\LuaJIT\src\luajit.exe"
if not defined LUAC32_EXE set "LUAC32_EXE=%~dp0..\..\..\Lua_5_1_4\src\luac32.exe"
if not defined YZST_LUA_ROOT set "YZST_LUA_ROOT=E:\YSZT_lua_decrypted"
if not defined YZST_TRIPLE_OUT set "YZST_TRIPLE_OUT=%~dp0..\..\build\generated\yzst_triple"

if not exist "%PYTHON%" (
  echo [ERROR] python missing: %PYTHON%
  exit /b 1
)
if not exist "%LJ_EXE%" (
  echo [ERROR] luajit.exe missing: %LJ_EXE%
  exit /b 1
)
if not exist "%LUAC32_EXE%" (
  echo [ERROR] luac32.exe missing: %LUAC32_EXE%
  exit /b 1
)

echo === build_three_packs: plain_enc / lnum_enc / lj_enc ===
echo YZST_LUA_ROOT=%YZST_LUA_ROOT%
echo YZST_TRIPLE_OUT=%YZST_TRIPLE_OUT%
echo LJ_EXE=%LJ_EXE%
echo LUAC32_EXE=%LUAC32_EXE%

"%PYTHON%" "%~dp0build_three_packs.py" --luajit "%LJ_EXE%" --luac32 "%LUAC32_EXE%" --lua-root "%YZST_LUA_ROOT%" --out "%YZST_TRIPLE_OUT%" %*
exit /b %ERRORLEVEL%
