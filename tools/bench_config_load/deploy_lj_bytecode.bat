@echo off
setlocal
cd /d "%~dp0"

set "PYTHON=E:\msys64\mingw64\bin\python.exe"
set "LJ_EXE=%~dp0..\..\..\LuaJIT\src\luajit.exe"
set "YZST_GAME_ROOT=E:\YZST"
set "YZST_LUA_ROOT=E:\YZST_lua_decrypted"

if not exist "%LJ_EXE%" (
  echo [ERROR] luajit.exe missing: %LJ_EXE%
  exit /b 1
)
if not exist "%PYTHON%" (
  echo [ERROR] python missing: %PYTHON%
  exit /b 1
)

echo === deploy FULL LuaJIT bytecode to E:\YZST\src ===
"%PYTHON%" "%~dp0deploy_lj_bytecode.py"
exit /b %ERRORLEVEL%
